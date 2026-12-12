#!/usr/bin/env python3
"""Attribute sampled PCs to generated source regions using the matching ELF.

Call-associated regions include synchronization, dispatch and the guest return
address push. Their sample share is NOT a measurement of removable overhead.
"""
import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess


def guest_anchors(text):
    return {m[2]: int(m[1], 16) for m in re.finditer(r'\+([0-9A-F]+) ((?:__imp__|reg_)?sub_[0-9A-F]{8})', text)}


def read_snapshots(path, thread):
    snapshots, current = [], None
    epoch, last_n = 0, 0
    def finish():
        if current and sum(current['P'].values()) == current['samples'] and sum(current['S'].values()) == current['samples']:
            snapshots.append(current)
    for line in path.read_text(errors='replace').splitlines():
        if 'profdata: ' not in line:
            continue
        prefix, data = line.split('profdata: ', 1)
        words = data.split()
        if len(words) % 3:
            continue
        for i in range(0, len(words), 3):
            kind, key, value = words[i:i+3]
            if kind == 'T':
                finish()
                current = None
                if int(key, 16) != thread:
                    continue
                n = int(value)
                if n < last_n:
                    epoch += 1
                last_n = n
                timestamp = re.search(r'\[\s*(\d+\.\d+)\]', prefix)
                current = {'samples': n, 'seconds': float(timestamp[1]) if timestamp else None,
                           'epoch': epoch, 'P': {}, 'S': {}, 'I': {}}
            elif current and kind in ('P', 'S', 'I'):
                address, count = int(key, 16), int(value)
                if address in current[kind] and current[kind][address] != count:
                    raise ValueError('conflicting duplicate histogram entry')
                current[kind][address] = count
    finish()
    if not snapshots:
        raise ValueError('no complete PC/self histogram snapshots for this thread')
    return [s for s in snapshots if s['epoch'] == snapshots[-1]['epoch']]


def region_table(path):
    owner, guest, mnemonic, operands = None, None, None, ''
    rows = [None]
    for line in path.read_text().splitlines():
        entry = re.match(r'X86_FUNC\(__imp__(sub_[0-9A-F]{8})\)', line)
        if not entry and line.startswith(('extern "C"', 'static inline')):
            # pass_esp emits private entries and inline leaves before the
            # public wrappers. Forward declarations have no opening brace.
            entry = re.search(r'\buint32_t (?:reg|local)_(sub_[0-9A-F]{8})\([^;]*\)\s*\{', line)
        if entry:
            owner, guest, mnemonic, operands = entry[1], None, None, ''
        insn = re.match(r'\s*// ([0-9A-F]{8}) (\S+)\s*(.*)', line)
        if insn:
            guest, mnemonic, operands = int(insn[1], 16), insn[2], insn[3]
        if 'X86_WEAK_ALIAS(' in line or 'X86_TRACED_FUNC(' in line:
            owner = None
        if not owner:
            rows.append(None)
            continue
        category = 'generated body'
        if mnemonic is None:
            category = 'generated entry'
        elif mnemonic == 'call':
            category = 'generated direct call region' if operands.startswith('0x') else 'generated indirect call region'
        elif mnemonic.startswith('ret'):
            category = 'generated return region'
        elif mnemonic == 'jmp' and 'return;' in line and ('sub_' in line or 'x86_icall' in line or 'x86_kernel' in line):
            category = 'generated tail-call region'
        rows.append((owner, guest, category, mnemonic, operands))
    return rows


def symbolize(tool, elf, pcs):
    command = [str(tool), '-a', '-f', '-C', '-i', '-e', str(elf)]
    result = subprocess.run(command, input=''.join(f'0x{x:X}\n' for x in pcs), text=True, capture_output=True, check=True)
    frames, address, pending = {}, None, None
    for line in result.stdout.splitlines():
        if re.fullmatch(r'0x[0-9a-fA-F]+', line):
            address = int(line, 16)
            frames[address] = []
            pending = None
        elif pending is None:
            pending = line
        else:
            frames[address].append((pending, line))
            pending = None
    if set(frames) != set(pcs):
        raise ValueError('incomplete symbolization')
    return frames


def sampled_instructions(tool, elf, pcs):
    wanted = set(pcs)
    result = {}
    process = subprocess.Popen([str(tool), '-d', str(elf)], stdout=subprocess.PIPE, text=True)
    for line in process.stdout:
        m = re.match(r'\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)\s*(.*)', line)
        if m and int(m[1], 16) in wanted:
            result[int(m[1], 16)] = (m[2], m[3])
    if process.wait():
        raise RuntimeError('objdump failed')
    return result


def arm_class(op):
    if op.startswith(('ld', 'st')):
        return 'load/store'
    if op.startswith(('fcvt', 'scvtf', 'ucvtf')):
        return 'FP conversion'
    if op in ('fdiv', 'fsqrt'):
        return 'FP divide/sqrt'
    if op.startswith('f'):
        return 'other FP'
    if op in ('bl', 'blr'):
        return 'call instruction'
    if op.startswith('ret'):
        return 'return instruction'
    if op.startswith('b.') or op in ('cbz', 'cbnz', 'tbz', 'tbnz'):
        return 'conditional branch'
    if op in ('b', 'br'):
        return 'unconditional branch'
    return 'other/unknown'


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('log', type=Path)
    p.add_argument('elf', type=Path)
    p.add_argument('--thread', type=lambda x: int(x, 16), default=0x14)
    p.add_argument('--start-seconds', type=float)
    p.add_argument('--end-seconds', type=float)
    p.add_argument('--json', type=Path, required=True)
    p.add_argument('--addr2line', type=Path,
                   help='Override the SDK symbolizer, e.g. llvm-addr2line for Clang inline frames')
    p.add_argument("--source-prefix-map", action="append", default=[], metavar="OLD=NEW",
                   help="Map relocated generated source paths recorded in DWARF")
    a = p.parse_args()
    source_maps = []
    for mapping in a.source_prefix_map:
        old, separator, new = mapping.partition("=")
        if not separator or not old or not new:
            p.error("--source-prefix-map requires OLD=NEW")
        source_maps.append((Path(old), Path(new)))
    tools = Path(os.environ.get('DEVKITPRO', '/opt/devkitpro'))/'devkitA64/bin'
    nm = subprocess.check_output([str(tools/'aarch64-none-elf-nm'), '-n', '--defined-only', str(a.elf)], text=True)
    symbols = {}
    for line in nm.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[1] in 'TtWw':
            symbols[fields[2]] = int(fields[0], 16)
    logged = guest_anchors(a.log.read_text(errors='replace'))
    mismatches = [(name, address, symbols.get(name)) for name, address in logged.items() if symbols.get(name) != address]
    if not logged or mismatches:
        raise ValueError(f'ELF layout mismatch: {len(mismatches)} of {len(logged)} logged guest-function anchors differ; {mismatches[:3]}')
    reports = read_snapshots(a.log, a.thread)
    def at(seconds):
        if seconds is None:
            return reports[-1]
        usable = [r for r in reports if r['seconds'] is not None and r['seconds'] <= seconds]
        if not usable:
            raise ValueError(f'no complete snapshot before {seconds} seconds')
        return usable[-1]
    end = at(a.end_seconds)
    start = at(a.start_seconds) if a.start_seconds is not None else None
    counts = Counter(end['P'])
    if start:
        for pc, n in start['P'].items():
            counts[pc] -= n
        if any(n < 0 for n in counts.values()):
            raise ValueError('cumulative counters decreased within the selected epoch')
    counts = Counter({pc: n for pc, n in counts.items() if n})
    total = sum(counts.values())
    if total != end['samples'] - (start['samples'] if start else 0) or not total:
        raise ValueError('invalid sample window')
    known = [pc for pc in counts if pc != 0xFFFFFFFF]
    frames = symbolize(a.addr2line or tools/'aarch64-none-elf-addr2line', a.elf, known)
    instructions = sampled_instructions(tools/'aarch64-none-elf-objdump', a.elf, known)
    tables, source_hashes = {}, {}
    categories, functions, sites, details = Counter(), Counter(), Counter(), []
    guest_ops, native_ops, region_ops, region_memory = Counter(), Counter(), Counter(), Counter()
    for pc, n in counts.items():
        stack = frames.get(pc, [])
        name = stack[-1][0] if stack else '(outside module)'
        category, site, location = 'other native/runtime', None, None
        guest, mnemonic, operands = None, None, ''
        if not stack:
            category = 'outside module'
        elif stack[0][0].startswith(('x86_icall', 'x86_kernel')):
            category = 'dispatch helper'
        for function, source in reversed(stack):
            m = re.match(r'(.*/x86_recomp\.[^/:]+\.cpp):(\d+)(?:\s.*)?$', source)
            if not m:
                continue
            path, line = Path(m[1]), int(m[2])
            if line == 0:  # DWARF has no source line for this instruction.
                category = 'unmapped source'
                continue
            for old, new in source_maps:
                if path.is_relative_to(old):
                    path = new / path.relative_to(old)
                    break
            if path not in tables:
                tables[path] = region_table(path)
                source_hashes[str(path)] = hashlib.sha256(path.read_bytes()).hexdigest()
            table = tables[path]
            row = table[line] if line < len(table) else None
            expected = re.search(r'(sub_[0-9A-F]{8})', function)
            if row is None or not expected or row[0] != expected[1]:
                raise ValueError(f'generated source/ELF mismatch at {source}, function {function}, row {row}')
            _, guest, category, mnemonic, operands = row
            location = source
            if category not in ('generated body', 'generated entry'):
                site = (row[0], guest, category, str(path), line)
                sites[site] += n
            break
        categories[category] += n
        functions[(category, name)] += n
        if category == 'generated body':
            guest_ops[mnemonic] += n
        native, native_args = instructions.get(pc, ('?', ''))
        native_ops[native] += n
        region_ops[(category, arm_class(native))] += n
        memory = None
        if native.startswith(('ld', 'st')):
            memory = 'explicit host SP/FP operand' if re.search(r'\[(?:sp|x29)(?:,|\])', native_args) else 'other memory operand'
            region_memory[(category, memory)] += n
        details.append({'pc': pc, 'samples': n, 'category': category, 'function': name, 'location': location,
                        'guest': guest, 'guest_mnemonic': mnemonic, 'guest_operands': operands,
                        'arm_mnemonic': native, 'arm_operands': native_args, 'memory_operand_class': memory})
    result = {'elf': str(a.elf.resolve()), 'elf_sha256': hashlib.sha256(a.elf.read_bytes()).hexdigest(),
              'log_sha256': hashlib.sha256(a.log.read_bytes()).hexdigest(), 'matching_guest_function_anchors': len(logged),
              'binary_identity': 'layout matches logged anchors; historical log has no binary hash',
              'epoch': end['epoch'], 'start_seconds': start['seconds'] if start else None, 'end_seconds': end['seconds'],
              'samples': total, 'categories': dict(categories),
              'generated_body_guest_mnemonics': dict(guest_ops.most_common()), 'arm_mnemonics': dict(native_ops.most_common()),
              'region_arm_classes': [{'category': k[0], 'arm_class': k[1], 'samples': n}
                                     for k, n in region_ops.most_common()],
              'region_memory_operands': [{'category': k[0], 'operand_class': k[1], 'samples': n}
                                         for k, n in region_memory.most_common()],
              'sites': [{'function': k[0], 'guest': k[1], 'category': k[2], 'file': k[3], 'line': k[4], 'samples': n}
                        for k, n in sites.most_common()],
              'functions': [{'category': k[0], 'function': k[1], 'samples': n} for k, n in functions.most_common()],
              'source_sha256': source_hashes, 'pcs': details,
              'source_prefix_maps': [dict(old=str(old), new=str(new)) for old, new in source_maps],
              'limitations': ['periodic paused-thread samples include waiting states, not just running CPU',
                              'call regions include necessary guest work; their share is not removable overhead',
                              'source-line attribution can move with compiler scheduling; this is not an instruction-exact cost split']}
    a.json.write_text(json.dumps(result, indent=2) + '\n')
    print(f'{total} samples, epoch {end["epoch"]}, {result["start_seconds"]}..{result["end_seconds"]} seconds; {len(logged)} matching guest-function anchors')
    for category, n in categories.most_common():
        print(f'{100*n/total:6.2f}% {n:8} {category}')
    print('Generated body by guest mnemonic (% of all samples):')
    for mnemonic, n in guest_ops.most_common(15):
        print(f'{100*n/total:6.2f}% {mnemonic}')
    print('Call-region shares include necessary guest work; they are not measurements of removable overhead.')


if __name__ == '__main__':
    main()
