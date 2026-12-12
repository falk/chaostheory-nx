#!/usr/bin/env python3
"""Compare the SC3 resource reference shortcut with CallGuest and the translated routine."""
import argparse
from pathlib import Path
import shlex
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk', type=Path, required=True)
    parser.add_argument('--gen', type=Path, required=True)
    parser.add_argument('--cxx', default='c++')
    parser.add_argument('--runner', default='')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    runtime = args.sdk / 'runtime'
    dispatch = (runtime / 'cpu/dispatch.cpp').read_text()
    start = dispatch.index('uint32_t CallGuest(X86Context')
    wrapper = dispatch[start:dispatch.index('\n}', start) + 2]
    # The target is fixed. Resolve it directly without initializing the dispatch table.
    call = 'x86_icall(ctx, g_base, fn);'
    if wrapper.count(call) != 1:
        parser.error('unexpected CallGuest implementation')
    wrapper = wrapper.replace(call, 'ctx.last_icall = fn; __imp__sub_00425080(ctx, g_base);')
    sig = 'X86_FUNC(__imp__sub_00425080)'
    for path in sorted(args.gen.glob('x86_recomp.*.cpp')):
        text = path.read_text()
        if sig in text:
            start = text.index(sig)
            guest = text[start:text.index('\n}', start) + 2]
            break
    else:
        parser.error('missing SC3 D3D_InternalAddRef')
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / 'reference.inc'
        source.write_text(guest + '\n' + wrapper + '\n')
        exe = Path(tmp) / 'test'
        flags = ['-std=c++20', '-O2', '-fno-strict-aliasing', '-I' + str(root / 'src'),
                 '-I' + str(runtime), '-I' + tmp]
        subprocess.run(shlex.split(args.cxx) + flags +
                       [str(Path(__file__).with_suffix('.cpp')), '-o', str(exe)], check=True)
        subprocess.run(shlex.split(args.runner) + [str(exe)], check=True)


if __name__ == '__main__':
    main()
