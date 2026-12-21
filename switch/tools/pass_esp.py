#!/usr/bin/env python3
"""Pass guest ESP through a private AArch64 entry on eligible direct calls."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import subprocess

BODY = re.compile(
    r'^X86_FUNC\(__imp__(sub_[0-9A-F]{8})\) \{(.*?)^\}\n'
    r'X86_WEAK_ALIAS\(\1, __imp__\1\)$', re.M | re.S)

# Match only a straight-line store/call/reload sequence. Keep all context
# writes, including the caller's ESP store before potentially throwing calls.
EDGE = re.compile(
    r'ctx\.esp = x86_esp; '
    r'(?:(?:ctx\.e(?:bp|si|di) = x86_e\w+|ctx\.xmm\[\d\] = x86_xm\(x86_xmm\d\)); )*'
    r'(?P<call>(?P<name>sub_[0-9A-F]{8})\(ctx, base\);) '
    r'(?:(?:x86_e(?:ax|cx|dx|bx) = ctx\.e\w+|x86_fz = x86_fzmask\(ctx\.mxcsr\)); )*'
    r'(?P<load>x86_esp = ctx\.esp;)')
INIT = 'uint32_t x86_esp = ctx.esp;'
# No other function may have modified ctx.esp between entry and INIT.
PROLOGUE = re.compile(
    r'\s*(?:(?:X86_LOAD_FLAGS\(\);|uint32_t cf = 0, zf = 0, sf = 0, of = 0, pf = 0;|'
    r'uint32_t ca = 0, cb = 0;|\(void\)ca; \(void\)cb;|float fa = 0, fb = 0;|'
    r'\(void\)fa; \(void\)fb;|uint32_t x86_fz = x86_fzmask\(ctx\.mxcsr\);|'
    r'const uint32_t x86_frame = ctx\.esp;|try \{|uint32_t x86_e\w+ = ctx\.e\w+;)\s*)*')


def weak_aliases(nm, elf):
    text = subprocess.check_output([nm, '-n', elf], text=True)
    symbols = {name: (address, kind) for address, kind, name in
               re.findall(r'^(\w+) ([TW]) (\w+)$', text, re.M)}
    return {name for name, (address, kind) in symbols.items()
            if kind == 'W' and symbols.get('__imp__' + name) == (address, 'T')}


def declaration(name):
    return ('extern "C" __attribute__((noinline,visibility("hidden"))) uint32_t reg_'
            + name + '(X86Context& __restrict ctx, uint8_t* base, uint32_t sp)')


def transform(files, weak):
    eligible = set()
    for source in files.values():
        if 'X86_TRACED_FUNC(' in source or 'next_sp' in source or 'reg_sub_' in source:
            raise ValueError('expected untraced, unmodified hot partitions')
        matches = list(BODY.finditer(source))
        if len(matches) != source.count('X86_FUNC(__imp__'):
            raise ValueError('unrecognized translated body or alias')
        for match in matches:
            name, body = match.groups()
            if (name in weak and body.count(INIT) == 1 and
                    PROLOGUE.fullmatch(body.partition(INIT)[0]) and
                    not re.search(r'\breturn\s+|\[.*\]\s*\(.*\)\s*\{', body)):
                eligible.add(name)

    used = Counter()

    def rewrite_edge(match):
        name = match['name']
        if name not in eligible:
            return match[0]
        used[name] += 1
        call = 'uint32_t next_sp = reg_' + name + '(ctx, base, x86_esp);'
        return match[0].replace(match['call'], call).replace(match['load'], 'x86_esp = next_sp;')

    def redirect(match):
        body = match[2]
        lines = (EDGE.sub(rewrite_edge, line) if 'X86_PUSHL(' in line else line
                 for line in body.splitlines(True))
        return match[0].replace(body, ''.join(lines))

    changed = {path: BODY.sub(redirect, source) for path, source in files.items()}

    def split_entry(match):
        name, body = match.groups()
        if name not in used:
            return match[0]
        private = body.replace(INIT, 'uint32_t x86_esp = sp;').replace('return;', 'return ctx.esp;')
        wrapper = match[0].replace(body, '\n\t(void)reg_' + name + '(ctx, base, ctx.esp);\n')
        return declaration(name) + ' {' + private + '\treturn ctx.esp;\n}\n' + wrapper

    declarations = ''.join(declaration(name) + ';\n' for name in sorted(used))
    for path, source in changed.items():
        first, rest = BODY.sub(split_entry, source).split('\n', 1)
        if first != '#include "x86_recomp_shared.h"':
            raise ValueError(f'unexpected partition header in {path}')
        changed[path] = first + '\n' + declarations + rest
    return changed, used


# The zero-link branch of SC3's 0017A9E6 reads bit 9 and returns without
# exporting flags. These two callers keep different registers in locals.
# Pin the translated bodies as well as the profile's function map.
MATERIAL_BODIES = {
    '0017A9E6': '8c1a30dd53f58c5bfe2b9105fe7fd10f521d8a50c718d0da415c63d1a9d9e131',
    '00178D32': 'c8eb94b91d9c693847dd1bb265387f98d306ebc66f1bad30c99a280660b9bdb2',
    '001C539B': '2e8255ac3311064735dcfda04e89cccde4c881a3fc0539d01aa2490db04fbc77',
}


def material_call(line, pc):
    """Keep the original dispatch for linked objects and overlapping guest frames."""
    bp, di = ('x86_ebp', 'ctx.edi') if pc == '001C53D7' else ('ctx.ebp', 'x86_edi')
    # The return PC has already been pushed. The link read can move ahead
    # of the three callee pushes only if its four bytes miss all twelve.
    prefix, sep, rest = line.partition('; { ctx.eax = x86_eax;')
    if not sep or 'X86_PUSHL(' not in prefix:
        return line
    return prefix + f""";
        if (t == 0x0017A9E6u && (uint32_t)(x86_ecx + 0xA0u - (x86_esp - 15)) > 14 &&
            !X86_EMEM32(X86_EP(x86_ecx, 0xA0u))) {{
            ctx.last_icall = t;
            X86_MEM32(x86_esp - 4) = {bp};
            X86_MEM32(x86_esp - 8) = x86_ecx;
            X86_MEM32(x86_esp - 12) = {di};
            x86_eax = (X86_EMEM32(X86_EP(x86_ecx, 0x98u)) >> 9) & 1;
            x86_esp += 4;
        }} else {{ ctx.eax = x86_eax;""" + rest


ARRAY_BODIES = {
    '00011674': '24694ecbe44f43557ff3fe8d47bd2dc314cfa20d69b9e07eeb102849b41b5a59',
    '00188D91': '1f30661cbd645c46ae2dda4397aefd2ef662e0c153ba021e9db5d2ac6da4d962',
    '0022FFB5': 'a17f60898d75e2791e1d9e13e5dced33c044d62c5868b36a7d5a44546344a87a',
}


def specialize_array(changed, bodies, inline, sites):
    """Reuse the guarded leaves' mapping and override checks for whole arrays."""
    callbacks = {'00188D91', '0022FFB5'}
    if not callbacks.issubset(inline) or not callbacks.issubset(sites.get('00011686', [])):
        return
    if any(hashlib.sha256(bodies.get(t, '').encode()).hexdigest() != digest
           for t, digest in ARRAY_BODIES.items()):
        return
    entry = declaration('sub_00011674') + ' {'
    for path, source in changed.items():
        if entry in source:
            helper = Path(__file__).with_name('array_ctor.inc').read_text()
            guard = '\n    if (ConstructArray(ctx, base, sp)) return ctx.esp;'
            changed[path] = source.replace(entry, helper + entry + guard)
            return


# 00236169 checks a four-entry list and calls 00231B72 for every match.
# The two profiled virtual methods differ only in the list offset.
SLOT_BODIES = {
    '000A95FE': '528044e26b84905031b3179b139d7ce609056a5508941f1dc0c34c9925a586d5',
    '00182CBD': '218c3fe71615a2df214d451314d7b7da663cd3b5061cba89e3a89e3bdf8b84bb',
    '00236169': '7bfe8dfe7647ddb5ce408c8970b4b0cc206550a46790c3dd95e3544cb4533d9a',
}


def specialize_slots(changed, bodies, inline, sites):
    targets = {'00182CBD', '000A95FE'}
    if not targets <= inline or not targets <= set(sites.get('002362C1', [])):
        return
    if any(hashlib.sha256(bodies.get(t, '').encode()).hexdigest() != digest
           for t, digest in SLOT_BODIES.items()):
        return
    for path, source in changed.items():
        marker = '// 002362C1 call [eax+0xD0]'
        if marker not in source:
            continue
        start = source.index(marker)
        end = source.index('\n}', start)
        body = source[start:end]
        push = 'X86_PUSHL(0x2362C7u); '
        loop = 'loc_002362D8:'
        if push not in body or loop not in body or 'loc_0023631D:' not in body:
            return
        # Both stack pushes precede the leaf reads. The caller has all
        # its GPRs in locals and materializes them at the next call or return.
        body = body.replace(push, push + """
        if (t == 0x00182CBDu || t == 0x000A95FEu) {
            ctx.last_icall = t;
            uint32_t slots = x86_ecx + (t == 0x00182CBDu ? 0x328u : 0x3C0u);
            x86_eax = slots;
            if (!X86_MEM8(x86_esp + 4)) {
                x86_edx = X86_MEM32(slots) ? 0u : X86_MEM32(slots + 4) ? 1u :
                          X86_MEM32(slots + 8) ? 2u : X86_MEM32(slots + 12) ? 3u : 4u;
                x86_ecx = slots + x86_edx * 4;
                if (x86_edx == 4) x86_eax = 0;
            }
            x86_esp += 8;
        } else """, 1)
        # Only skip a complete miss. A match can modify later slots.
        # The loop index must not alias either input. EAX and the flags
        # are overwritten by the next node load and test at 0023631D.
        body = body.replace(loop, """    {
        const uint32_t list = X86_MEM32(x86_ebp - 16), current = X86_MEM32(x86_edi);
        const uint32_t index = x86_ebp - 4;
        if (index - list >= 16 && list - index >= 4 && index - x86_edi >= 4 && x86_edi - index >= 4 &&
            X86_MEM32(list) != current && X86_MEM32(list + 4) != current &&
            X86_MEM32(list + 8) != current && X86_MEM32(list + 12) != current) {
            X86_MEM32(index) = 4;
            x86_ecx = 3;
            goto loc_0023631D;
        }
    }
""" + loop, 1)
        changed[path] = source[:start] + body + source[end:]
        return


# Restrict the fast path to known, inlineable GPR leaves. Guest memory can
# alias the emulated stack, so keep the target read, push and leaf in order.
# Unknown helpers, flag loads, SIMD, SEH and calls keep the full sync.
GPRS = 'eax ecx edx ebx esp ebp esi edi'.split()
SAFE_OPS = {'X86_EP', 'X86_BARRIER', 'X86_PARITY', 'X86_PUSHL'}
SAFE_OPS.update(f'X86_{kind}{width}' for kind in ('MEM', 'EMEM') for width in (8, 16, 32, 64))


def narrow_guard(line, target, body):
    """Move a verified leaf guard before the full dispatch register save."""
    if set(re.findall(r'\bX86_\w+', body)) - SAFE_OPS:
        return line
    if re.search(r'\b(?:try|throw|asm|static|volatile)\b|\bx86_\w+\s*\(', body):
        return line
    regs = set(re.findall(r'\bctx\.(\w+)', body))
    if 'esp' not in regs or not regs.issubset(GPRS) or re.search(r'\bctx\b(?!\.)', body):
        return line
    call = f'ctx.last_icall = t; leaf_{target}(ctx, base); '
    branch = f'if (t == 0x{target}u) {{ {call}}} else '
    if line.count(branch) != 1:
        return line
    prefix, sep, rest = line.partition('); { ctx.')
    if not sep or 'X86_PUSHL(0x' not in prefix or not rest.endswith('} }\n'):
        return line
    rest = 'ctx.' + rest
    save = rest.partition('if (t == ')[0]
    reload = rest.partition('x86_icall_site(')[2].partition('); } ')[2]
    if not re.fullmatch(r'(?:ctx\.\w+(?:\[\d\])? = [^;]+; )+', save):
        return line
    stores = ''.join(f'ctx.{r} = x86_{r}; ' for r in GPRS if r in regs)
    loads = ''.join(f'x86_{r} = ctx.{r}; ' for r in GPRS if r in regs)
    if any(f'ctx.{r} = x86_{r}; ' not in save or f'x86_{r} = ctx.{r}; ' not in reload for r in regs):
        return line
    if stores == save:
        return line
    # Other guards and the miss path retain the complete original transfers.
    return (prefix + '); ' + f'if (t == 0x{target}u) {{ {stores}{call}{loads}}} else {{ '
            + rest.replace(branch, '', 1))



MESH_BODIES = {
    '001837AA': '4d78b3f35d75fe213d36aabe4b40aa91d59f682b21119941f99e4cf0ef7c6c23',
    '0011EFB6': 'e45b3bf9e576add04d30a05d2370906d8008cbd539a6db9eb698c465d89cdbe2',
    '0019D5D1': 'bf0fdd1ae2acb0e773379969d05cfa5fd09dd7fc2852258029a34cbd26eddb62',
    '001B87CB': '1d539a321decb37d737a671e953b25e8623c178adc159d5918ad79a2e171f037',
    '001C53EE': 'a4dedb85204baa9c79775246fbc0248dae099e059d9be19f8405f9544921d702',
    '001C5809': '3c39ba609a0c3181b0a176131a01e1e71ee5d53efb1f4857008ed62810e0cbba',
    '001C62C9': '31b5ab7f932bd6f2776b667ba94c170694c1ce9d2ac82a7a421a897413bb4d0f',
    '001C539B': MATERIAL_BODIES['001C539B'],
    '0017A9E6': MATERIAL_BODIES['0017A9E6'],
    '001C541D': '8a59b47ee89ecf50d87465b21bb8563c94d2aa0775e8b6a2e5931872779ca845',
    '0023B58B': '9a371bd408f79f6e2a58a262fff8dac2fa52a2fe80952917227f2abfbde2804d',
}
MESH_TARGETS = set(MESH_BODIES) - {'0019D5D1', '001B87CB'}


# The same small methods recur during material selection for static and skinned sections.
MESH_CALLS = {
    '0019D71E': 'empty', '0019DF5C': 'empty',
    '0019DDA9': 'slot', '001B8D49': 'slot',
    **dict.fromkeys(('0019DDC8', '0019DDE3', '0019DDF8', '001B8DE5', '001B8E03', '001B8E23',
                     '001B8E43', '001B8E51', '001B9495', '001B94AF', '001B94C3', '001B951F',
                     '001B955A', '001B9568'), 'predicate'),
}


def mesh_leaf(line, kind):
    prefix, sep, rest = line.partition('; { ctx.eax = x86_eax;')
    if not sep or 'X86_PUSHL(' not in prefix:
        raise ValueError('unexpected mesh leaf dispatch')
    if kind == 'slot':
        hit = """if (t == 0x1837AAu) {
            ctx.last_icall = t;
            uint32_t i = X86_EMEM32(X86_EP(x86_esp, 4));
            if (int32_t(i) < int32_t(X86_EMEM32(X86_EP(x86_ecx, 0x1B4)))) {
                x86_ecx = X86_EMEM32(X86_EP(x86_ecx, 0x1B0));
                x86_eax = X86_MEM32(x86_ecx + 4 * i);
            } else x86_eax = 0;
            x86_esp += 8;
        }"""
    elif kind == 'empty':
        hit = 'if (t == 0x11EFB6u) { ctx.last_icall = t; x86_esp += 4; }'
    else:
        hit = """if (t == 0x1C541Du || t == 0x23B58Bu) {
            ctx.last_icall = t;
            x86_eax = (x86_eax & 0xFFFFFF00u) | uint32_t(t == 0x23B58Bu);
            x86_esp += 4;
        }"""
    return prefix + ';\n        ' + hit + ' else { ctx.eax = x86_eax;' + rest


def specialize_mesh(changed, bodies, weak):
    """Reuse the generator's exact context synchronization on a virtual miss."""
    if any(hashlib.sha256(bodies.get(t, '').encode()).hexdigest() != h for t, h in MESH_BODIES.items()):
        raise ValueError('unexpected SC3 mesh or material translation')
    if not {'sub_' + t for t in MESH_TARGETS} <= weak:
        raise ValueError('SC3 mesh method has an override')
    path, = [name for name, src in changed.items() if 'loc_0019DE4A:' in src]
    lines = changed[path].splitlines(True)
    seen = Counter()
    for i, line in enumerate(lines):
        pc = re.match(r'\s*// ([0-9A-F]{8}) call ', line)
        if pc and pc[1] in MESH_CALLS:
            seen[pc[1]] += 1
            lines[i + 1] = mesh_leaf(lines[i + 1], MESH_CALLS[pc[1]])
    if seen != Counter({pc: 1 for pc in MESH_CALLS}):
        raise ValueError('missing or duplicated mesh leaf call')
    src = ''.join(lines)
    start = src.index('loc_0019DE4A:') + len('loc_0019DE4A:\n')
    end = src.index('\t// 0019DED5 mov', start)
    # Use the unguarded +9C call as the template for the four predicates.
    line = src[src.index('\t// 0019DE7A call', start):end].splitlines()[1]
    fallback = line.split('X86_PUSHL(0x19DE80u); ', 1)[1].removesuffix(' }')
    if fallback.count('x86_icall_site(') != 1 or fallback.count('&x86_icache[37]') != 1:
        raise ValueError('unexpected mesh predicate dispatch')
    section = Path(__file__).with_name('mesh_section.inc').read_text()
    section = section.replace('// INSERT_PREDICATE_DISPATCH', fallback.replace('&x86_icache[37]', 'site'))
    submit = src[src.index('\t// 0019DECF call', start):end].splitlines()[1]
    section = section.replace('// INSERT_SECTION_DISPATCH', submit.strip())
    src = src[:start] + section + src[end:]
    for pc, cache in [('0019DECF', 40), ('001B8E82', 123), ('001B959B', 139)]:
        call = f'x86_icall_site(ctx, base, t, &x86_icache[{cache}]);'
        if src.count(call) != 1:
            raise ValueError(f'unexpected mesh material dispatch at {pc}')
        src = src.replace(call, call.replace('x86_icall_site', 'DispatchMesh'))
    first, rest = src.split('\n', 1)
    changed[path] = first + '\n' + Path(__file__).with_name('mesh_submit.inc').read_text() + rest


# Entry points for the two renderer section layouts, the indexed wrapper,
# and the material dirty-list and pass dispatch. Bind only this translation.
MESH_DRAW = {
    '0019651E': ('bb21d33dafd2c3597a8604fe86d3067d950b4bdf5cfad76475811ddf29a3e34c', 'DrawMeshSection<false>'),
    '001A1B95': ('bdd32b6f15946dcf24bd8303d72ea2e0cc9d7f18e37c91d57063a4f3ccf8ddc9', 'DrawMeshSection<true>'),
    '00269BD9': ('8854ebc1e6bdcf8bf858f488cae592bb3af215c30e3755a2d41817e9db02c2df', 'MeshIndexed'),
    '001C5436': ('2eadacbd63a816efb17bffa1f78f5361b7b36669b66b33bc7a6296340ac791e9', 'DispatchMeshPass'),
    '00278534': ('dfde5572df929343c47d98cf0581c0a3d0fd5fc8d01aa16ba4aa9d7865a42f40', 'BindMeshPass'),
}


def native_sections(changed, bodies, weak):
    for pc, (digest, _) in MESH_DRAW.items():
        if hashlib.sha256(bodies.get(pc, '').encode()).hexdigest() != digest or 'sub_' + pc not in weak:
            raise ValueError(f'unsupported native mesh binding at {pc}')
    seen = Counter()
    for path, source in changed.items():
        includes = set()

        def dispatch(match):
            pc = match[1][4:]
            if pc not in MESH_DRAW:
                return match[0]
            if 'reg_sub_' + pc in match[2]:
                raise ValueError(f'private entry would bypass native mesh code at {pc}')
            seen[pc] += 1
            fn = MESH_DRAW[pc][1]
            includes.add('mesh_pass.inc' if fn.endswith('Pass') else 'mesh_draw.inc')
            start, end = match.span(2)
            return (source[match.start():start] + f'\n    {fn}(ctx, base);\n' +
                    source[end:match.end()])

        source = BODY.sub(dispatch, source)
        if includes:
            first, rest = source.split('\n', 1)
            helpers = ''.join(Path(__file__).with_name(name).read_text() for name in sorted(includes))
            changed[path] = first + '\n' + helpers + rest
    if seen != Counter({pc: 1 for pc in MESH_DRAW}):
        raise ValueError('missing or duplicated native mesh entry')


def guard_indirect(files, changed, weak, mapping, profile, narrow=False, mesh_submit=False):
    """Specialize observed sc3 targets, retaining the original cached dispatch on a miss."""
    if hashlib.sha256(mapping).hexdigest() not in (profile['mapping_sha256'], profile.get('fresh_mapping_sha256')):
        raise ValueError('indirect profile requires the matching sc3 function map')
    table, continuations = mapping.decode().split('const uint32_t X86Continuations[] = {')
    blocked = {int(a, 16) for a in re.findall(r'0x(\w+)u,', continuations.split('};')[0])}
    targets = {t for choices in profile['sites'].values() for t in choices}
    if mesh_submit:
        targets.update(MESH_TARGETS)
        targets.update(MESH_DRAW)
    addresses = {int(t, 16): [] for t in targets}
    for addr, symbol in re.findall(r'\{0x(\w+)u, (\w+)\}', table):
        if int(addr, 16) in addresses:
            addresses[int(addr, 16)].append(symbol)
    for t in targets:
        if (not re.fullmatch('[0-9A-F]{8}', t) or int(t, 16) in blocked or
                addresses[int(t, 16)] != ['sub_' + t]):
            raise ValueError(f'not a unique function entry: {t}')

    bodies = {name[4:]: body for source in files.values() for name, body in BODY.findall(source)}
    inline = set(profile['inline'])
    for t in inline:
        body = bodies.get(t, '')
        if (t not in targets or 'sub_' + t not in weak or not body or len(body.splitlines()) >= 45 or
                re.search(r'x86_icall|call |static |X86_FUNC|sub_|asm|try |throw', body)):
            raise ValueError(f'unsafe indirect leaf: {t}')

    sites = profile['sites']
    guarded = set(inline)
    material = ('sub_0017A9E6' in weak and
                all(hashlib.sha256(bodies.get(t, '').encode()).hexdigest() == digest
                    for t, digest in MATERIAL_BODIES.items()))
    reduced = 0
    hits = Counter()
    call = re.compile(r'x86_icall_site\(ctx, base, t, &x86_icache\[\d+\]\);')
    result = {}
    for path, source in changed.items():
        lines = source.splitlines(True)
        helpers = {}
        for i, line in enumerate(lines):
            pc = re.match(r'\s*// ([0-9A-F]{8}) call ', line)
            if not pc or pc[1] not in sites:
                continue
            hits[pc[1]] += 1
            guards = []
            for t in sites[pc[1]]:
                if t in inline:
                    helpers[t] = (f'static inline __attribute__((always_inline)) void leaf_{t}'
                                  '(X86Context& __restrict ctx, uint8_t* base) {' + bodies[t] + '}\n')
                fn = ('leaf_' if t in inline else 'sub_') + t
                guards.append(f'if (t == 0x{t}u) {{ ctx.last_icall = t; {fn}(ctx, base); }} else ')
            lines[i + 1], n = call.subn(lambda m: ''.join(guards) + '{ ' + m[0] + ' }', lines[i + 1])
            if n != 1:
                raise ValueError(f'unrecognized indirect call at {pc[1]}')
            if material and pc[1] in ('00178D48', '001C53D7') and '0017A9E6' in sites[pc[1]]:
                lines[i + 1] = material_call(lines[i + 1], pc[1])
                guarded.add('0017A9E6')
            elif narrow and pc[1] != '002362C1':
                for t in sites[pc[1]]:
                    if t in inline:
                        fast = narrow_guard(lines[i + 1], t, bodies[t])
                        if fast != lines[i + 1]:
                            lines[i + 1] = fast
                            reduced += 1
                            break
        result[path] = lines[0] + ''.join(helpers.values()) + ''.join(lines[1:])
    if hits != Counter({pc: 1 for pc in sites}):
        raise ValueError('indirect call sites missing or duplicated')
    specialize_array(result, bodies, inline, sites)
    specialize_slots(result, bodies, inline, sites)
    if narrow:
        print(f'Narrowed register synchronization at {reduced} indirect sites')
    if mesh_submit:
        specialize_mesh(result, bodies, weak)
        native_sections(result, bodies, weak)
        guarded.update(MESH_TARGETS)
        guarded.update(MESH_DRAW)
    changed.update(result)
    return {'sub_' + t for t in guarded}


def inline_leaves(changed, used):
    """Inline only already verified private entries with no nested guest calls."""
    leaves = {}
    for source in changed.values():
        for match in re.finditer(r'^extern "C" [^\n]*?uint32_t reg_(sub_[0-9A-F]{8})\([^\n]*?\) \{(.*?)^\}',
                                 source, re.M | re.S):
            name, body = match.groups()
            if name not in used or not match[0].startswith(declaration(name) + ' {'):
                continue
            if len(body.splitlines()) > 100 or re.search(r'x86_icall|call |static |X86_FUNC|sub_|asm|try |throw', body):
                continue
            leaves[name] = ('static inline __attribute__((always_inline)) uint32_t local_' + name +
                            '(X86Context& __restrict ctx, uint8_t* base, uint32_t sp) {' + body + '}\n')

    counts = Counter()
    for path, source in changed.items():
        first, rest = source.split('\n', 1)
        definitions = {}

        def replace(match):
            name = match[1]
            if name not in leaves:
                return match[0]
            definitions[name] = leaves[name]
            counts[name] += 1
            return 'next_sp = local_' + name + '('

        rest = re.sub(r'next_sp = reg_(sub_[0-9A-F]{8})\(', replace, rest)
        changed[path] = first + '\n' + ''.join(definitions.values()) + rest
    return counts


def add_mesh_cull(files, changed, used):
    """Use the original epilogue for the primary static mesh call only."""
    name = 'sub_0019D5D1'
    matches = [(path, m[2]) for path, source in files.items()
               for m in BODY.finditer(source) if m[1] == name]
    if len(matches) != 1 or name not in used:
        raise ValueError('expected one eligible sc3 static mesh function')
    path, body = matches[0]
    # The branch depends on the exact guest stack layout and control flow.
    digests = ('bf0fdd1ae2acb0e773379969d05cfa5fd09dd7fc2852258029a34cbd26eddb62',
               '119ba7d01a66de42a703ff2964b7522b9c3f58a433164e906b3a002a28ad36d9')
    site = '\t// 0019D5FB mov eax, [ebp+0x60]'
    if hashlib.sha256(body.encode()).hexdigest() not in digests or changed[path].count(site) != 1:
        raise ValueError('unrecognized sc3 static mesh translation')
    guard = """\tif (X86_MEM32(sp) == 0x20EBF1u && !X86_MEM32(sp + 28)) {
        uint32_t object = X86_MEM32(sp + 4), view = X86_MEM32(sp + 8);
        if (object && view && OutsideMeshView(base + object, base + view)) goto loc_0019DF84;
    }
"""
    # Embed the helper so editing it invalidates the partition's object.
    first, rest = changed[path].split('\n', 1)
    helper = Path(__file__).with_name('mesh_cull.h').read_text()
    changed[path] = first + '\n' + helper + rest.replace(site, guard + site)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('elf', type=Path)
    parser.add_argument('--nm', required=True)
    parser.add_argument('--verify', action='store_true')
    parser.add_argument('--mesh-submit', action='store_true')
    parser.add_argument('--mesh-cull', action='store_true')
    parser.add_argument('--inline-leaves', action='store_true')
    parser.add_argument('--narrow-calls', action='store_true')
    parser.add_argument('--indirect-profile', type=Path)
    args = parser.parse_args()
    if args.mesh_submit and (not args.indirect_profile or args.narrow_calls):
        parser.error('--mesh-submit requires an indirect profile and owns its register guards')
    manifest = args.output / 'esp_calls.json'
    guards = args.output / 'indirect_leaves.json'
    weak = weak_aliases(args.nm, args.elf)
    if args.verify:
        missing = set(json.loads(manifest.read_text())) - weak
        if args.indirect_profile:
            missing.update(set(json.loads(guards.read_text())) - weak)
        if missing:
            parser.error(f'private entry would bypass an override: {sorted(missing)}')
        return
    if args.source.resolve() == args.output.resolve():
        parser.error('use a separate output directory')
    files = {f.name: f.read_text() for f in args.source.glob('x86_recomp.hot.*.cpp')}
    changed, used = transform(files, weak)
    if args.mesh_cull:
        add_mesh_cull(files, changed, used)
    if args.inline_leaves:
        counts = inline_leaves(changed, used)
        print(f'Inlined {len(counts)} translated leaves at {sum(counts.values())} direct call sites')
    if args.indirect_profile:
        guarded = guard_indirect(files, changed, weak, (args.source / 'x86_func_mapping.cpp').read_bytes(),
                                 json.loads(args.indirect_profile.read_text()), args.narrow_calls, args.mesh_submit)
    if not used:
        parser.error('no eligible direct calls in hot partitions')
    args.output.mkdir(parents=True, exist_ok=True)
    for name, text in changed.items():
        path = args.output / name
        if not path.exists() or path.read_text() != text:
            path.write_text(text)
    if args.indirect_profile:
        guards.write_text(json.dumps(sorted(guarded)) + '\n')
    manifest.write_text(json.dumps(used, sort_keys=True, indent=2) + '\n')
    print(f'ESP argument and return enabled for {sum(used.values())} calls to {len(used)} functions')


if __name__ == '__main__':
    main()
