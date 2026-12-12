#!/usr/bin/env python3
"""Conservative memory attribution using live DWARF parameter locations.

Requires pyelftools (tested with 0.32). --derived additionally follows live
ctx/base roots through conservative straight-line ARM pointer operations.
Unresolved accesses must not be counted as guest-data accesses or good code.
"""
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import subprocess

from arm_origins import trace

from elftools.elf.elffile import ELFFile
from elftools.dwarf.descriptions import describe_form_class
from elftools.dwarf.locationlists import LocationParser, LocationExpr, LocationEntry, BaseAddressEntry


def attribute(die, name):
    seen = set()
    while die is not None and die.offset not in seen:
        seen.add(die.offset)
        if name in die.attributes:
            return die.attributes[name]
        ref = next((k for k in ('DW_AT_abstract_origin', 'DW_AT_specification') if k in die.attributes), None)
        die = die.get_DIE_from_attribute(ref) if ref else None
    return None


def register(expr):
    # Entry values, dereferences, pieces and stack-value expressions are NOT
    # current physical-register locations. Do not guess their current values.
    if len(expr) == 1 and 0x50 <= expr[0] <= 0x6F:
        return f'x{expr[0] - 0x50}'
    return None


def live_registers(parser, die, lo, hi):
    attr = die.attributes.get('DW_AT_location')
    if not attr:
        return []
    loc = parser.parse_from_attribute(attr, die.cu['version'], die)
    if isinstance(loc, LocationExpr):
        reg = register(loc.loc_expr)
        return [(lo, hi, reg)] if reg else []
    top = die.cu.get_top_DIE().attributes.get('DW_AT_low_pc')
    base = top.value if top else 0
    ranges = []
    for entry in loc:
        if isinstance(entry, BaseAddressEntry):
            base = entry.base_address
        elif isinstance(entry, LocationEntry):
            reg = register(entry.loc_expr)
            if not reg or entry.begin_offset < 0:  # default/unsupported location
                continue
            start = entry.begin_offset + (0 if entry.is_absolute else base)
            end = entry.end_offset + (0 if entry.is_absolute else base)
            ranges.append((max(start, lo), min(end, hi), reg))
    return ranges


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('regions', type=Path)
    p.add_argument('elf', type=Path)
    p.add_argument('--json', type=Path, required=True)
    p.add_argument('--derived', action='store_true', help='infer aliases within straight-line ARM blocks')
    p.add_argument('--objdump', type=Path, default=Path('/opt/devkitpro/devkitA64/bin/aarch64-none-elf-objdump'))
    p.add_argument('--source-prefix-map', action='append', default=[], metavar='OLD=NEW')
    a = p.parse_args()
    source_maps = []
    for value in a.source_prefix_map:
        old, sep, new = value.partition('=')
        if not sep or not old or not new:
            p.error('--source-prefix-map requires OLD=NEW')
        source_maps.append((Path(old), Path(new)))
    data = json.loads(a.regions.read_text())
    if hashlib.sha256(a.elf.read_bytes()).hexdigest() != data['elf_sha256']:
        raise ValueError('ELF hash differs from the source-region report')
    pcs = sorted(row['pc'] for row in data['pcs'] if row['category'].startswith('generated ') and
                 row['arm_mnemonic'].startswith(('ld', 'st')))
    wanted_sources = set(data['source_sha256'])
    locations, functions = {}, {}
    matched_units = 0
    with a.elf.open('rb') as stream:
        dwarf = ELFFile(stream).get_dwarf_info()
        parser = LocationParser(dwarf.location_lists())
        for cu in dwarf.iter_CUs():
            top = cu.get_top_DIE()
            name = top.attributes.get('DW_AT_name')
            if not name:
                continue
            source = Path(name.value.decode(errors='replace'))
            for old, new in source_maps:
                if source.is_relative_to(old):
                    source = new / source.relative_to(old)
                    break
            if str(source) not in wanted_sources:
                continue
            if hashlib.sha256(source.read_bytes()).hexdigest() != data['source_sha256'][str(source)]:
                raise ValueError(f'generated source hash changed: {source}')
            matched_units += 1
            matched = 0
            for die in cu.iter_DIEs():
                if die.tag != 'DW_TAG_subprogram' or 'DW_AT_low_pc' not in die.attributes or 'DW_AT_high_pc' not in die.attributes:
                    continue
                lo = die.attributes['DW_AT_low_pc'].value
                high = die.attributes['DW_AT_high_pc']
                hi = high.value + (lo if describe_form_class(high.form) == 'constant' else 0)
                selected = pcs[bisect_left(pcs, lo):bisect_left(pcs, hi)]
                if not selected:
                    continue
                parameters = {'ctx': [], 'base': []}
                for child in die.iter_children():
                    if child.tag != 'DW_TAG_formal_parameter':
                        continue
                    n = attribute(child, 'DW_AT_name')
                    key = n.value.decode() if n else None
                    if key in parameters:
                        parameters[key] = live_registers(parser, child, lo, hi)
                for pc in selected:
                    regs = {key: [reg for start, end, reg in value if start <= pc < end]
                            for key, value in parameters.items()}
                    if pc in locations and locations[pc] != regs:
                        raise ValueError(f'ambiguous overlapping function locations at {pc:X}')
                    locations[pc] = regs
                if a.derived:
                    key = (lo, hi)
                    if key in functions and functions[key] != parameters:
                        raise ValueError(f'ambiguous function parameters at {lo:X}')
                    functions[key] = parameters
                matched += 1
            print(f'DWARF {Path(name.value.decode()).name}: {matched} sampled functions', flush=True)
            # pyelftools 0.32 retains every decoded DIE in each CU. We retain
            # only copied register ranges, so release that cache between CUs.
            # Referenced declarations can be parsed again if a later CU needs one.
            cu._dielist.clear()
            cu._diemap.clear()
    if not matched_units or not locations:
        raise ValueError('no sampled generated DWARF functions matched; check --source-prefix-map')
    inferred = {}
    if a.derived:
        intervals = sorted(functions)
        # Overlapping non-identical function ranges cannot be assigned a unique
        # entry state. Direct DWARF classification still handles their PCs.
        overlap = set()
        high, owner = 0, None
        for interval in intervals:
            lo, hi = interval
            if lo < high:
                overlap.update((owner, interval))
            if hi > high:
                high, owner = hi, interval
        intervals = [interval for interval in intervals if interval not in overlap]
        starts = [lo for lo, _ in intervals]
        instructions = {interval: [] for interval in intervals}
        command = [str(a.objdump), '-d', str(a.elf)]
        process = subprocess.Popen(command, stdout=subprocess.PIPE, text=True)
        for line in process.stdout:
            match = re.match(r'\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)\s*(.*)', line)
            if not match:
                continue
            pc = int(match[1], 16)
            index = bisect_right(starts, pc) - 1
            if index >= 0 and pc < intervals[index][1]:
                instructions[intervals[index]].append((pc, match[2], match[3].split('//')[0].strip()))
        if process.wait():
            raise RuntimeError('objdump failed')
        wanted = set(pcs)
        for interval, code in instructions.items():
            inferred.update(trace(code, functions[interval], wanted))
    counts, by_region, details = Counter(), Counter(), []
    wanted_pcs = set(pcs)
    for row in data['pcs']:
        if row['pc'] not in wanted_pcs:
            continue
        pc, n = row['pc'], row['samples']
        m = re.search(r'\[(x\d+|sp)(?:,|\])', row['arm_operands'])
        base = m[1] if m else None
        regs = locations.get(pc, {'ctx': [], 'base': []})
        ctx, guest = base in regs['ctx'], base in regs['base']
        if base in ('sp', 'x29'):
            kind = 'explicit host SP/FP'
        elif ctx and guest:
            kind = 'unresolved: ambiguous debug registers'
        elif ctx:
            kind = 'direct live ctx register'
        elif guest:
            kind = 'direct live guest-base register'
        elif inferred.get(pc) in ('ctx', 'base', 'host'):
            kind = {'ctx': 'derived ctx address', 'base': 'derived guest-base address',
                    'host': 'derived host-stack address'}[inferred[pc]]
        else:
            kind = 'unresolved pointer origin'
        counts[kind] += n
        by_region[(row['category'], kind)] += n
        details.append(dict(row, memory_origin=kind, live_parameter_registers=regs))
    result = {'elf_sha256': data['elf_sha256'], 'matched_compilation_units': matched_units, 'matched_memory_pcs': len(locations), 'all_samples': data['samples'], 'memory_samples': sum(counts.values()),
              'counts': dict(counts), 'regions': [{'region': k[0], 'kind': k[1], 'samples': n} for k, n in by_region.most_common()],
              'pcs': details, 'method': 'live DWARF roots' + (' plus conservative within-block ARM pointer derivation' if a.derived else '; derived pointers unresolved'),
              'limitations': ['debug information can be incomplete in optimized code',
                              'source regions do not grade code quality', 'sampled PC does not establish cache-miss cost',
                              'derived addresses describe provenance, not a proof of object bounds',
                              'inference excludes computed-jump/exception functions and resets at branch targets, control flow and unsupported operations']}
    a.json.write_text(json.dumps(result, indent=2) + '\n')
    for kind, n in counts.most_common():
        print(f'{100*n/data["samples"]:6.2f}% of all samples: {kind}')


if __name__ == '__main__':
    main()
