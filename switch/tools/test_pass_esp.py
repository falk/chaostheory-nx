"""Regression cases for the optional direct-call convention."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import unittest

from sc3_config import matches
from pass_esp import add_mesh_cull, guard_indirect, inline_leaves, transform, weak_aliases

NAME = 'sub_00010000'
CALL = ('X86_PUSHL(0x10010u); { ctx.esp = x86_esp; ctx.esi = x86_esi; '
        'sub_00010000(ctx, base); x86_eax = ctx.eax; x86_esp = ctx.esp; }')
HEADER = '#include "x86_recomp_shared.h"\n'


def function(name, body):
    return (f'X86_FUNC(__imp__{name}) {{\n'
            f'    uint32_t x86_esp = ctx.esp;\n{body}\n}}\n'
            f'X86_WEAK_ALIAS({name}, __imp__{name})\n')


def fixture(call=CALL):
    callee = function(NAME, '    if (ctx.eax) { ctx.esp += 4; return; }\n'
                            '    ctx.esp = x86_esp + 12; return;')
    return {'a.cpp': HEADER + callee,
            'b.cpp': HEADER + function('sub_00010010', '    ' + call)}


class PassEsp(unittest.TestCase):
    def test_profile_identity(self):
        def sha(data):
            return hashlib.sha256(data).hexdigest()

        profile = {'mapping_sha256': sha(b'old'), 'fresh_mapping_sha256': sha(b'new'),
                   'hot_sha256': sha(hashlib.sha256(b'body').digest())}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            table = root / 'x86_func_mapping.cpp'
            body = root / 'x86_recomp.hot.0.cpp'
            body.write_bytes(b'body')
            for data in (b'old', b'new'):
                table.write_bytes(data)
                self.assertTrue(matches(root, profile))
            table.write_bytes(b'other')
            self.assertFalse(matches(root, profile))
            table.write_bytes(b'new')
            body.write_bytes(b'edited')
            self.assertFalse(matches(root, profile))
            body.unlink()
            self.assertFalse(matches(root, profile))

    def test_build_selection(self):
        switch = Path(__file__).resolve().parents[1]
        script = (switch / 'build.sh').read_text()
        block = script[script.index('hot_calls=0'):script.index('if [ "$hot_calls" = 1 ]; then')]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'switch').symlink_to(switch)
            (root / 'config').mkdir()
            body = root / 'x86_recomp.hot.0.cpp'
            body.write_bytes(b'body')
            (root / 'x86_func_mapping.cpp').write_bytes(b'map')
            config = root / 'config/sc3-indirect.json'
            config.write_text(json.dumps({
                'mapping_sha256': hashlib.sha256(b'map').hexdigest(),
                'fresh_mapping_sha256': 'other',
                'hot_sha256': hashlib.sha256(hashlib.sha256(b'body').digest()).hexdigest(),
            }))

            def check(expected, flags='', mesh='0'):
                env = dict(os.environ, REPO=tmp, GEN=tmp, IMAGE='sc3', COMMON=flags,
                           MESH_CULL=mesh, CT_HOT='1')
                result = subprocess.run(['bash', '-ec', block + 'echo "$hot_calls"'],
                                        env=env, capture_output=True, text=True)
                if expected is None:
                    self.assertNotEqual(result.returncode, 0)
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout.splitlines()[-1], expected)

            check('1')
            check('1', mesh='1')
            check('0', '-DXBE_CHECK_GUEST_ABI=1')
            check('0', '-DX86_ICALL_STATS')
            body.write_bytes(b'edited')
            check('0')
            check(None, mesh='1')
            config.write_text('broken')
            check(None)

    def test_indirect_guards(self):
        dispatch = 'x86_icall_site(ctx, base, t, &x86_icache[7]);'
        files = fixture('// 00010020 call [eax]\n    ' + dispatch)
        mapping = (b'{0x10000u, sub_00010000},\n'
                   b'const uint32_t X86Continuations[] = {\n};')
        profile = dict(mapping_sha256=hashlib.sha256(mapping).hexdigest(),
                       inline=['00010000'], sites={'00010020': ['00010000']})
        changed = files.copy()
        self.assertEqual(guard_indirect(files, changed, {NAME}, mapping, profile), {NAME})
        self.assertIn('if (t == 0x00010000u) { ctx.last_icall = t; leaf_00010000(ctx, base); } '
                      'else { ' + dispatch + ' }', changed['b.cpp'])
        for data, weak, reason in ((mapping, set(), 'unsafe'),
                                   (mapping + b' ', {NAME}, 'matching'),
                                   (mapping.replace(b'};', b'0x10000u,};'), {NAME}, 'unique')):
            config = profile.copy()
            if reason == 'unique':
                config['mapping_sha256'] = hashlib.sha256(data).hexdigest()
            with self.assertRaisesRegex(ValueError, reason):
                guard_indirect(files, files.copy(), weak, data, config)

    def test_inline_leaf_across_partitions(self):
        files = fixture(CALL + '\n    ' + CALL)
        changed, used = transform(files, {NAME})
        original = changed['a.cpp']
        self.assertEqual(inline_leaves(changed, used), {NAME: 2})
        self.assertEqual(changed['a.cpp'], original)
        self.assertEqual(changed['b.cpp'].count('uint32_t local_' + NAME), 1)
        self.assertEqual(changed['b.cpp'].count('next_sp = local_' + NAME), 2)
        self.assertIn('ctx.esp += 4; return ctx.esp;', changed['b.cpp'])

    def test_inline_leaf_exclusions(self):
        for extra in ('sub_00023456(ctx, base);', 'static int i;', 'x86_icall(ctx, base, 1);',
                      'ctx.eax++;\n' * 100):
            files = fixture()
            files['a.cpp'] = files['a.cpp'].replace('if (ctx.eax)', extra + '\n    if (ctx.eax)')
            changed, used = transform(files, {NAME})
            before = changed.copy()
            self.assertEqual(inline_leaves(changed, used), {})
            self.assertEqual(changed, before)

    def test_mesh_cull_requires_known_translation(self):
        mesh = 'sub_0019D5D1'
        files = {path: text.replace(NAME, mesh) for path, text in fixture().items()}
        for weak, reason in ((set(), 'eligible'), ({mesh}, 'unrecognized')):
            changed, used = transform(files, weak)
            before = changed.copy()
            with self.assertRaisesRegex(ValueError, reason):
                add_mesh_cull(files, changed, used)
            self.assertEqual(changed, before)

    def test_cross_partition(self):
        changed, used = transform(fixture(), {NAME})
        self.assertEqual(used, {NAME: 1})
        self.assertIn('uint32_t x86_esp = sp;', changed['a.cpp'])
        self.assertIn('ctx.esp += 4; return ctx.esp;', changed['a.cpp'])
        self.assertIn('ctx.esp = x86_esp + 12; return ctx.esp;', changed['a.cpp'])
        self.assertIn('(void)reg_sub_00010000(ctx, base, ctx.esp);', changed['a.cpp'])
        self.assertIn('ctx.esp = x86_esp; ctx.esi = x86_esi; uint32_t next_sp = '
                      'reg_sub_00010000(ctx, base, x86_esp); x86_eax = ctx.eax; '
                      'x86_esp = next_sp;', changed['b.cpp'])

    def test_opaque_calls(self):
        for call in (CALL.replace('ctx.esp = x86_esp;', ''),
                     CALL.replace('x86_esp = ctx.esp;', ''),
                     CALL.replace('ctx.esi = x86_esi;', 'hook(ctx);'),
                     CALL.replace(NAME, 'x86_icall'),
                     CALL.replace('X86_PUSHL(0x10010u);', '')):
            original = fixture(call)
            self.assertEqual(transform(original, {NAME}), (original, {}))

    def test_unknown_prologue(self):
        original = fixture()
        original['a.cpp'] = original['a.cpp'].replace('uint32_t', 'hook(ctx); uint32_t')
        self.assertEqual(transform(original, {NAME}), (original, {}))

    def test_traced_and_already_transformed(self):
        for files in (transform(fixture(), {NAME})[0], {'a.cpp': HEADER + 'X86_TRACED_FUNC('}):
            with self.assertRaises(ValueError):
                transform(files, {NAME})

    @unittest.skipUnless(shutil.which('cc') and shutil.which('nm'), 'needs host C compiler and nm')
    def test_native_override(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            (path / 'guest.c').write_text(
                'void __imp__sub_00010000(void) {}\n'
                'void sub_00010000(void) __attribute__((weak,alias("__imp__sub_00010000")));\n'
                'int main(void) { sub_00010000(); return 0; }\n')
            (path / 'native.c').write_text('void sub_00010000(void) {}\n')
            for native in (False, True):
                sources = ['guest.c', 'native.c'] if native else ['guest.c']
                subprocess.run(['cc', *sources, '-o', 'test'], cwd=path, check=True)
                weak = weak_aliases('nm', path / 'test')
                self.assertEqual(NAME in weak, not native)
                if native:
                    self.assertEqual(transform(fixture(), weak), (fixture(), {}))


if __name__ == '__main__':
    unittest.main()
