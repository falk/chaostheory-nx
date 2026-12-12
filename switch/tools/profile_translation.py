#!/usr/bin/env python3
"""Summarize matching sampled-PC regions and conservative address provenance."""
import argparse
from collections import Counter
import json
from pathlib import Path


def report(regions, memory):
    if regions['elf_sha256'] != memory['elf_sha256']:
        raise ValueError('ELF hashes differ')
    total = regions['samples']
    if total != memory['all_samples']:
        raise ValueError('sample totals differ')
    by_pc = {r['pc']: r for r in regions['pcs']}
    origins = {}
    for row in memory['pcs']:
        if row['pc'] in origins or row['pc'] not in by_pc or row['samples'] != by_pc[row['pc']]['samples']:
            raise ValueError('memory PC/sample mismatch')
        origins[row['pc']] = row['memory_origin']
    buckets, native, contexts = Counter(), Counter(), Counter()
    for row in regions['pcs']:
        generated = row['category'].startswith('generated ')
        origin = origins.get(row['pc'])
        if generated and row['arm_mnemonic'].startswith(('ld', 'st')) and origin is None:
            raise ValueError('missing generated memory PC')
        if origin:
            bucket = ('guest architectural context memory' if 'ctx' in origin else
                      'guest address-space memory' if 'guest-base' in origin else
                      'host stack memory' if 'host' in origin else 'unresolved generated memory')
        else:
            bucket = 'other generated instructions' if generated else 'runtime, dispatch or unmapped source'
        buckets[bucket] += row['samples']
        if bucket == 'guest architectural context memory':
            contexts[(row['function'], row['category'])] += row['samples']
        if not generated:
            native[row['function']] += row['samples']
    if sum(buckets.values()) != total:
        raise ValueError('sample accounting failed')
    lines = ['# Translation cost evidence', '',
             f'{total:,} hardware wall-time samples; matching ELF `{regions["elf_sha256"]}`.', '',
             '| Exclusive instruction/address class | Samples | Share |',
             '|---|---:|---:|']
    for key, count in buckets.most_common():
        lines.append(f'| {key} | {count:,} | {count/total:.2%} |')
    lines += ['', 'These classes describe sampled execution, not removable overhead. Guest-address memory includes legitimate game data and guest stack accesses. Host stack includes ABI saves and restores as well as spills. Context accesses may be required for observable guest state. Unknown origins remain unknown.', '',
              '## Largest architectural-context locations', '',
              '| Function | Source region | Samples | Share of all |', '|---|---|---:|---:|']
    for (function, category), count in contexts.most_common(15):
        lines.append(f'| `{function}` | {category} | {count} | {count/total:.2%} |')
    lines += ['', '## Largest runtime or unmapped functions', '', '| Function | Samples | Share of all |', '|---|---:|---:|']
    for function, count in native.most_common(15):
        lines.append(f'| `{function}` | {count} | {count/total:.2%} |')
    lines += ['', 'Periodic paused-thread samples include waits and loading. Source attribution can move with compiler scheduling. No cache misses, retired-instruction counts, call frequencies or recoverable milliseconds are measured here. Do not multiply these mixed-window shares by warmed CPU frame time. Controlled, matched-scene hardware variants are required to establish savings.', '']
    return '\n'.join(lines)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('regions', type=Path)
    parser.add_argument('memory', type=Path)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.out.write_text(report(json.loads(args.regions.read_text()), json.loads(args.memory.read_text())))
