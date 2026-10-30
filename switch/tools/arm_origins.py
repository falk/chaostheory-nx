"""Conservative AArch64 pointer provenance within straight-line blocks.

Tags describe address derivation, not cache misses or useful work. A 32-bit
write destroys a host pointer. Calls, branches and branch targets end tracking;
live DWARF parameter registers can re-establish a root in the next block.
"""
import re


def reg(text):
    text = text.strip()
    if text == 'sp':
        return text
    match = re.fullmatch(r'[xw](\d+)', text)
    return 'x' + match[1] if match and int(match[1]) < 31 else None


def control(op):
    return op in ('b', 'bl', 'br', 'blr', 'ret', 'eret', 'svc', 'hvc', 'smc', 'brk', 'cbz', 'cbnz', 'tbz', 'tbnz') or op.startswith('b.')


def branch_target(op, operands):
    if not control(op):
        return None
    match = re.search(r'(?:^|,)\s*([0-9a-f]+)\s*(?:<[^>]*>)?\s*$', operands)
    return int(match[1], 16) if match else None


def transfer(state, op, operands):
    # Preserve memory writeback origins: adding a displacement retains the root.
    # Loaded values are not pointers to the memory object they came from.
    args = [part.strip() for part in operands.split(',')]
    if not args:
        return
    dest = reg(args[0])
    origin = None
    if (dest and args[0].startswith('x')) or args[0] == 'sp':
        if op == 'mov' and len(args) == 2 and (args[1].startswith('x') or args[1] == 'sp'):
            origin = state.get(reg(args[1]))
        elif op in ('add', 'sub') and len(args) >= 3 and (args[1].startswith('x') or args[1] == 'sp'):
            left = state.get(reg(args[1]))
            # Register offsets may be integer displacements. Never combine two
            # independently known pointers or propagate a truncated W root.
            right = state.get(reg(args[2]))
            if left and not right:
                origin = left
        elif op in ('csel', 'csinc', 'csinv', 'csneg') and len(args) >= 3:
            # Only plain CSEL preserves either pointer without transformation.
            left, right = state.get(reg(args[1])), state.get(reg(args[2]))
            if op == 'csel' and args[1].startswith('x') and args[2].startswith('x') and left == right:
                origin = left
    no_dest = op in ('cmp', 'cmn', 'tst', 'ccmp', 'ccmn', 'fcmp', 'fcmpe', 'prfm', 'nop', 'hint', 'dmb', 'dsb', 'isb') or control(op)
    status_store = op in ('stxr', 'stlxr', 'stxp', 'stlxp')
    store = op.startswith('st') and not status_store
    known = op in ('mov', 'movz', 'movk', 'movn', 'add', 'adds', 'sub', 'subs', 'adc', 'adcs', 'sbc', 'sbcs',
                   'neg', 'negs', 'and', 'ands', 'orr', 'orn', 'eor', 'eon', 'bic', 'bics', 'mvn',
                   'lsl', 'lsr', 'asr', 'ror', 'lslv', 'lsrv', 'asrv', 'rorv', 'extr',
                   'ubfx', 'sbfx', 'ubfiz', 'sbfiz', 'ubfm', 'sbfm', 'bfi', 'bfxil',
                   'uxtb', 'uxth', 'sxtb', 'sxth', 'sxtw', 'clz', 'cls', 'rbit', 'rev', 'rev16', 'rev32',
                   'mul', 'madd', 'msub', 'mneg', 'smull', 'umull', 'smulh', 'umulh',
                   'smaddl', 'umaddl', 'smsubl', 'umsubl', 'sdiv', 'udiv', 'adr', 'adrp',
                   'csel', 'csinc', 'csinv', 'csneg', 'cset', 'csetm', 'cinc', 'cinv', 'cneg',
                   'mrs', 'msr', 'fadd', 'fsub', 'fmul', 'fdiv', 'fmadd', 'fmsub', 'fnmadd', 'fnmsub',
                   'fmov', 'fcvt', 'fcvtzs', 'fcvtzu', 'fcvtns', 'fcvtnu', 'scvtf', 'ucvtf',
                   'fabs', 'fneg', 'fsqrt', 'fmin', 'fmax', 'fminnm', 'fmaxnm', 'fcsel',
                   'frintn', 'frintm', 'frintp', 'frintz', 'frinta', 'frintx', 'frinti')
    load = bool(re.fullmatch(r'(?:ldr\w*|ldur\w*|ldtr\w*|ldar\w*|ld[an]?p|ld[ax]*xr\w*|ld[ax]*xp|ld[1-4]r?)', op))
    if not (known or no_dest or store or status_store or load):
        state.clear()
        state['sp'] = 'host'
        return
    if dest and not no_dest and not store:
        state.pop(dest, None)
        if origin:
            state[dest] = origin
    if op in ('ldp', 'ldpsw', 'ldnp', 'ldxp', 'ldaxp', 'casp', 'caspa', 'caspal', 'caspl') and len(args) >= 2:
        second = reg(args[1])
        if second:
            state.pop(second, None)


def trace(instructions, parameters, wanted):
    """Return origins at selected PCs, seeded only by live DWARF ctx/base roots."""
    # Computed jumps and exception landing pads have entry edges that this
    # straight-line analysis cannot reconstruct. Keep direct DWARF attribution
    # but decline to infer any aliases in those functions.
    if any(op in ('br', 'braa', 'brab', 'braaz', 'brabz') or '__cxa_' in operands or '_Unwind_' in operands
           for _, op, operands in instructions):
        return {}
    targets = {target for _, op, operands in instructions if (target := branch_target(op, operands)) is not None}
    state, output = {'sp': 'host'}, {}
    previous = None
    for pc, op, operands in instructions:
        if pc in targets or previous is not None and pc != previous + 4:
            state = {'sp': 'host'}
        seeds = {}
        for key, ranges in parameters.items():
            for start, end, physical in ranges:
                if start <= pc < end:
                    seeds.setdefault(physical, set()).add(key)
        for physical, kinds in seeds.items():
            state.pop(physical, None)
            if len(kinds) == 1:
                state[physical] = next(iter(kinds))
        if pc in wanted:
            memory = re.search(r'\[(x\d+|sp)(?:,|\])', operands)
            output[pc] = state.get(memory[1]) if memory else None
        transfer(state, op, operands)
        if control(op):
            state = {'sp': 'host'}
        previous = pc
    return output
