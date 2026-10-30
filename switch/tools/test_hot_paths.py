#!/usr/bin/env python3
"""Differential hot-path checks, including the emitted guest append/growth code.

python3 switch/tools/test_hot_paths.py --sdk out/cfd-sdk --generated out/cfd-gen
Use --cxx aarch64-linux-gnu-g++ --runner 'qemu-aarch64 -L /usr/aarch64-linux-gnu'
to exercise NEON as well. Generated guest code remains in the ignored build dir.
"""
import argparse
import pathlib
import shlex
import subprocess


def main():
    root = pathlib.Path(__file__).resolve().parents[2]
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--sdk', type=pathlib.Path, default=root / 'sdk')
    p.add_argument('--generated', type=pathlib.Path, default=root / 'out/cfd-gen')
    p.add_argument('--out', type=pathlib.Path, default=root / 'out/hot-path-tests')
    p.add_argument('--cxx', default='c++')
    p.add_argument('--runner', default='')
    p.add_argument('--sanitize', action='store_true')
    a = p.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    wanted = {'000A1C15': 'reference_add_unique', '0003A3E0': 'sub_0003A3E0',
              '00011908': 'sub_00011908'}
    bodies = ['#include "x86_recomp_shared.h"\n']
    for path in sorted(a.generated.glob('x86_recomp.*.cpp')):
        text = path.read_text()
        for address in list(wanted):
            marker = f'X86_FUNC(__imp__sub_{address})'
            start = text.find(marker)
            if start < 0:
                continue
            end = text.index('\nX86_WEAK_ALIAS', start)
            bodies.append(text[start:end].replace(marker, f'X86_FUNC({wanted.pop(address)})'))
        if not wanted:
            break
    if wanted:
        p.error(f'missing generated reference functions: {wanted}')
    ref = a.out / 'reference.cpp'
    ref.write_text('\n'.join(bodies))
    exe = a.out / 'hot-path-tests'
    cmd = shlex.split(a.cxx) + ['-std=gnu++20', '-O2', '-g', '-fno-strict-aliasing',
                              '-ffp-contract=off', '-DCT_IMAGE_SC3', '-I' + str(root / 'src'),
                              '-I' + str(a.sdk / 'runtime'), '-I' + str(a.generated)]
    if a.sanitize:
        cmd += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    cmd += [str(root / 'switch/tests/hot_paths.cpp'), str(ref),
            str(root / 'src/game/hot_tarray.cpp'), str(root / 'src/game/hot_match.cpp'),
            '-o', str(exe)]
    subprocess.run(cmd, check=True)
    subprocess.run(shlex.split(a.runner) + [str(exe)], check=True)


if __name__ == '__main__':
    main()
