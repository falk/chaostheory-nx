#!/usr/bin/env python3
"""Export matched generated-code PC samples as a Clang text sample profile.

This is a flat source-line profile, without inline contexts or branch stacks.
Source and ELF hashes must match the region report. Head counts are measured
entry-region samples, not invented invocation counts. Native functions are
excluded because this report does not provide their source/linkage mapping.
"""
import argparse
from bisect import bisect_right
from collections import Counter
import hashlib
import json
from pathlib import Path
import re


def definitions(text):
    ranges, current = [], None
    for line, value in enumerate(text.splitlines(), 1):
        match = re.match(r'X86_FUNC\(__imp__(sub_[0-9A-F]{8})\) \{', value)
        if match:
            if current:
                raise ValueError('nested or unclosed generated function')
            current = (line, match[1])
        elif current and value == '}':
            ranges.append((current[0], line, current[1]))
            current = None
    if current:
        raise ValueError('unclosed generated function')
    return ranges


def convert(data):
    sources = {}
    for name, expected in data['source_sha256'].items():
        payload = Path(name).read_bytes()
        if hashlib.sha256(payload).hexdigest() != expected:
            raise ValueError(f'generated source hash mismatch: {name}')
        ranges = definitions(payload.decode())
        sources[name] = ([row[0] for row in ranges], ranges)
    totals, heads, lines = Counter(), Counter(), {}
    ignored = 0
    for row in data['pcs']:
        count = row['samples']
        if type(count) is not int or count <= 0:
            raise ValueError('sample counts must be positive integers')
        if not row['category'].startswith('generated '):
            ignored += count
            continue
        match = re.fullmatch(r'(.+):(\d+)(?: \(discriminator (\d+)\))?', row['location'] or '')
        if not match or match[1] not in sources:
            raise ValueError(f'unmapped generated source location: {row["location"]}')
        path, line, discriminator = match[1], int(match[2]), int(match[3] or 0)
        starts, ranges = sources[path]
        index = bisect_right(starts, line) - 1
        if index < 0 or line > ranges[index][1]:
            raise ValueError(f'location outside generated function: {row["location"]}')
        start, _, owner = ranges[index]
        named = re.search(r'sub_[0-9A-F]{8}', row['function'])
        if not named or named[0] != owner:
            raise ValueError(f'function/source mismatch: {row["function"]} at {row["location"]}')
        symbol = '__imp__' + owner
        totals[symbol] += count
        heads[symbol] += count if row['category'] == 'generated entry' else 0
        lines.setdefault(symbol, Counter())[line-start, discriminator] += count
    if not totals or sum(totals.values()) + ignored != data['samples']:
        raise ValueError('empty profile or inconsistent sample total')
    output = []
    for symbol in sorted(totals):
        output.append(f'{symbol}:{totals[symbol]}:{heads[symbol]}')
        for (offset, discriminator), count in sorted(lines[symbol].items()):
            suffix = f'.{discriminator}' if discriminator else ''
            output.append(f' {offset}{suffix}: {count}')
    manifest = dict(functions=len(totals), generated_samples=sum(totals.values()), ignored_samples=ignored,
                    head_samples=sum(heads.values()), source_sha256=data['source_sha256'],
                    elf_sha256=data['elf_sha256'], log_sha256=data.get('log_sha256'),
                    limitations=['flat source-line profile; no reconstructed inline contexts or branch stacks',
                                 'head samples describe entry-region sampling, not exact invocation counts',
                                 'sampled PCs include stall time; counts are not retired-instruction frequencies',
                                 'source hashes do not establish the historical header/compiler build flags',
                                 data.get('binary_identity', 'binary identity not recorded')])
    return '\n'.join(output) + '\n', manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('regions', type=Path)
    parser.add_argument('--elf', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    args = parser.parse_args()
    data = json.loads(args.regions.read_text())
    if hashlib.sha256(args.elf.read_bytes()).hexdigest() != data['elf_sha256']:
        parser.error('ELF hash differs from the region report')
    try:
        profile, manifest = convert(data)
    except (ValueError, OSError) as error:
        parser.error(str(error))
    manifest['regions_sha256'] = hashlib.sha256(args.regions.read_bytes()).hexdigest()
    manifest['profile_sha256'] = hashlib.sha256(profile.encode()).hexdigest()
    args.output.write_text(profile)
    args.manifest.write_text(json.dumps(manifest, indent=2) + '\n')
    print(f'{manifest["functions"]} functions, {manifest["generated_samples"]} generated samples, '
          f'{manifest["head_samples"]} entry samples; flat source-line profile')


if __name__ == '__main__':
    main()
