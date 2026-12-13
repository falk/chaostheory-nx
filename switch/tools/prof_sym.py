#!/usr/bin/env python3
"""Build a console profiler function table from the matching ELF."""
import argparse
import os
import struct
import subprocess
import zlib
from pathlib import Path


def table(lines):
    pairs, names = bytearray(), bytearray()
    anchor = last = None
    best = ''

    def append():
        pairs.extend(struct.pack('<II', last, len(names)))
        names.extend(best.encode())
        names.append(0)

    # nm -n groups aliases. Keep only the shortest readable name per address.
    for line in lines:
        parts = line.rstrip('\n').split(' ', 2)
        if len(parts) < 3 or parts[1] not in 'TtWw':
            continue
        addr, name = int(parts[0], 16), parts[2]
        if name == 'ct_prof_anchor':
            anchor = addr
        if addr >= 1 << 32 or name.startswith('$'):
            continue
        if addr != last:
            if last is not None:
                append()
            last, best = addr, name[:120]
        elif len(name) < len(best):
            best = name[:120]
    if anchor is None:
        raise ValueError('no ct_prof_anchor')
    append()
    return anchor, pairs, names


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('elf', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('--compress', action='store_true')
    args = parser.parse_args()
    nm = Path(os.environ.get('DEVKITPRO', '/opt/devkitpro')) / 'devkitA64/bin/aarch64-none-elf-nm'
    with subprocess.Popen([nm, '-n', '-C', '--defined-only', args.elf], stdout=subprocess.PIPE, text=True) as proc:
        anchor, pairs, names = table(proc.stdout)
        if proc.wait():
            raise SystemExit(f'nm failed for {args.elf}')
    count = len(pairs) // 8
    with args.out.open('wb') as f:
        if args.compress:
            f.write(struct.pack('<4sIII', b'ZSYM', count, anchor, len(names)))
            for block in (pairs, names):
                packed = zlib.compress(block, 1)
                f.write(struct.pack('<I', len(packed)))
                f.write(packed)
        else:
            f.write(struct.pack('<4sII', b'BSYM', count, anchor))
            f.write(pairs)
            f.write(names)
    print(f'{count} functions, anchor {anchor:X}, {args.out}')


if __name__ == '__main__':
    main()
