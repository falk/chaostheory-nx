"""Differential test for the native mesh path. Run with the SC3 generated source directory."""
from pathlib import Path
import argparse
import subprocess
import tempfile
import shlex
from pass_esp import MESH_DRAW, native_sections, BODY, MESH_CALLS, MESH_TARGETS, mesh_leaf, specialize_mesh


def generate(source):
    files = {f.name: f.read_text() for f in source.glob('x86_recomp.hot.*.cpp')}
    bodies = {name[4:]: body for s in files.values() for name, body in BODY.findall(s)}
    weak = {'sub_' + t for t in MESH_TARGETS}
    specialize_mesh(files, bodies, weak)
    fast, = [s for s in files.values() if 'loc_0019DE4A:' in s]
    code = ['''#include "cpu/x86_ops.h"
#include <random>
static uint64_t x86_icache[200];
static void dispatch(X86Context&, uint8_t*, uint32_t);
#define x86_icall_site(c,b,t,x) dispatch(c,b,t)
''']
    for t in sorted(MESH_TARGETS):
        body = bodies[t]
        if t == '0017A9E6':
            # Exercise the translated unlinked branch. Linked calls use the
            # same external stub on both sides.
            body = body.split('loc_0017AA02:')[0] + 'loc_0017AA02: __builtin_trap();\nloc_0017AA52:' + body.split('loc_0017AA52:')[1]
        code.append(f'X86_FUNC(sub_{t}) {{' + body + '}\n')
    code.append(Path(__file__).with_name('mesh_submit.inc').read_text())
    for name, source in [('original', bodies['0019D5D1']), ('native', fast)]:
        section = source.split('loc_0019DE4A:\n')[1].split('// 0019DED5 mov')[0]
        code.append(f'static bool {name}(X86Context& ctx, uint8_t* base) {{\n')
        code.append('uint32_t cf=0,zf=0,sf=0,of=0,pf=0,ca=0,cb=0,x86_fz=0;\n')
        regs = ['eax','ecx','edx','ebx','esp','ebp','esi','edi']
        for r in regs:
            code.append(f'uint32_t x86_{r} = ctx.{r};\n')
        for i in range(4):
            code.append(f'x86_v4u x86_xmm{i} = x86_vu(ctx.xmm[{i}]);\n')
        code.append('bool drawn = false;\n' + section + '\ndrawn = true;\nloc_0019DF3E:\n')
        for r in regs:
            code.append(f'ctx.{r} = x86_{r};\n')
        for i in range(4):
            code.append(f'ctx.xmm[{i}] = x86_xm(x86_xmm{i});\n')
        code.append('return drawn;\n}\n')
    # Exercise each additional call independently, including unexpected targets.
    calls = ['static void leaf(bool fast, unsigned which, unsigned mode, X86Context& ctx, uint8_t* base) {',
             'uint32_t x86_fz=0;']
    for r in regs:
        calls.append(f'uint32_t x86_{r} = ctx.{r};')
    for i in range(8):
        calls.append(f'x86_v4u x86_xmm{i} = x86_vu(ctx.xmm[{i}]);')
    calls.append('switch (which) {')
    for index, (pc, kind) in enumerate(MESH_CALLS.items()):
        source = bodies['001B87CB' if pc.startswith('001B') else '0019D5D1']
        line = source.split('// '+pc+' call ')[1].splitlines()[1]
        address = line.split('uint32_t t = ')[1].split(';')[0]
        target = {'empty': '0x11EFB6', 'slot': '0x1837AA',
                  'predicate': '(mode & 1 ? 0x1C541D : 0x23B58B)'}[kind]
        calls.append(f'case {index}: {address} = mode == 2 ? 0x211001 : {target};')
        calls.append('if (fast) ' + mesh_leaf(line, kind) + ' else ' + line + ' break;')
    calls.append('}')
    for r in regs:
        calls.append(f'ctx.{r} = x86_{r};')
    for i in range(8):
        calls.append(f'ctx.xmm[{i}] = x86_xm(x86_xmm{i});')
    calls.append('}')
    calls.append(f'constexpr unsigned callCount = {len(MESH_CALLS)};')
    code.append('\n'.join(calls)+'\n')
    return ''.join(code) + Path(__file__).with_name('test_mesh_submit.cpp').read_text()


def draw_methods(source):
    files = {f.name: f.read_text() for f in source.glob('x86_recomp.hot.*.cpp')}
    original = {name[4:]: body for s in files.values() for name, body in BODY.findall(s)}
    native_sections(files, original, {'sub_' + pc for pc in MESH_DRAW})
    native = {name[4:]: body for s in files.values() for name, body in BODY.findall(s)}
    code = [Path(__file__).with_name(f).read_text() for f in ('mesh_draw.inc', 'mesh_pass.inc')]
    for pc in MESH_DRAW:
        assert native[pc] != original[pc]
        code.append(f'X86_FUNC(sub_{pc}) {{ if (scanMode) {{' + native[pc] +
                    'return; }' + original[pc] + '}\n')
    return ''.join(code)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('--runtime', type=Path, default=Path('out/nxlink/sdk/runtime'))
    parser.add_argument('--cxx', default='g++')
    parser.add_argument('--arm', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'mesh.cpp'
        (Path(tmp) / 'draw_methods.inc').write_text(draw_methods(args.source))
        for test in (generate(args.source), Path(__file__).with_name('test_mesh_draw.cpp').read_text()):
            src.write_text(test)
            flags = ['-std=c++20', '-O2', '-fno-strict-aliasing', '-I'+str(args.runtime)]
            compiler = shlex.split(args.cxx)
            if args.arm:
                # Compile the translated code with the same frontend as switch/build.sh.
                gcc = Path(compiler[0]).resolve()
                version = subprocess.check_output([gcc, '-dumpversion'], text=True).strip()
                inc = gcc.parents[1] / 'aarch64-none-elf/include'
                cpp = inc / 'c++' / version
                subprocess.run(['clang++', '--target=aarch64-none-elf', '-mcpu=cortex-a57', '-nostdinc++',
                                '-isystem', cpp, '-isystem', cpp/'aarch64-none-elf', '-isystem', inc,
                                *flags, '-DARM_TEST', '-ffunction-sections', '-c', src, '-o', tmp+'/test.o'], check=True)
                cmd = compiler + ['-nostdlib', '-static', '-Wl,--gc-sections', tmp+'/test.o', '-lc', '-lm', '-lgcc']
            else:
                cmd = compiler + flags + [str(src)]
            subprocess.run(cmd + ['-o', tmp+'/test'], check=True)
            subprocess.run((['qemu-aarch64'] if args.arm else []) + [tmp+'/test'], check=True)
        print('100000 material cases, 3000 per additional call and 50000 draw/pass cases passed')
