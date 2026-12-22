"""Regression cases for the optional direct-call convention."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from sc3_config import check, matches
from pass_esp import (BODY, MESH_DRAW, MESH_TARGETS, add_mesh_cull, declaration, guard_indirect,
                      inline_leaves, native_sections,
                      narrow_guard, specialize_array, specialize_slots, transform, weak_aliases)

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
    def test_narrow_guard(self):
        save = 'ctx.eax = x86_eax; ctx.esp = x86_esp; ctx.xmm[0] = x86_xm(x86_xmm0); '
        restore = 'x86_eax = ctx.eax; x86_esp = ctx.esp; x86_xmm0 = x86_vu(ctx.xmm[0]); '
        guard = 'if (t == 0x00010000u) { ctx.last_icall = t; leaf_00010000(ctx, base); } else '
        miss = '{ x86_icall_site(ctx, base, t, &x86_icache[1]); } '
        prefix = '{ uint32_t t = X86_MEM32(x86_eax); X86_PUSHL(0x20u); '
        line = prefix + '{ ' + save + guard + miss + restore + '} }\n'
        body = 'uint32_t x86_esp = ctx.esp; ctx.esp = x86_esp + 4;'
        fast = narrow_guard(line, '00010000', body)
        self.assertTrue(fast.startswith(prefix + 'if (t == 0x00010000u) { ctx.esp = x86_esp; '))
        self.assertTrue(fast.endswith('x86_esp = ctx.esp; } else { ' + save + miss + restore + '} }\n'))
        self.assertEqual(fast.count('ctx.last_icall = t;'), 1)
        for extra in ('ctx.df;', 'ctx.xmm[2];', 'x86_helper();', 'X86_LOAD_FLAGS();',
                      'throw x;', 'handler(ctx);', 'ctx.edx = 0;'):
            self.assertEqual(narrow_guard(line, '00010000', body + extra), line)
        for bad in (line.replace('x86_esp = ctx.esp;', ''), line.replace('X86_PUSHL', 'trace'),
                    line.replace(guard, guard * 2), line.replace('ctx.esp = x86_esp;', '')):
            self.assertEqual(narrow_guard(bad, '00010000', body), bad)


    def test_slot_scan_requires_verified_caller_and_both_targets(self):
        src = ('// 002362C1 call [eax+0xD0]\nX86_PUSHL(0x2362C7u); { fallback(); }\n'
               'loc_002362D8:\nscan();\nloc_0023631D:\nnext();\n}')
        targets = {'00182CBD', '000A95FE'}
        sites = {'002362C1': sorted(targets)}
        bodies = {key: key for key in targets | {'00236169'}}
        hashes = {key: hashlib.sha256(body.encode()).hexdigest() for key, body in bodies.items()}
        with patch('pass_esp.SLOT_BODIES', hashes):
            changed = {'part': src}
            for key in bodies:
                specialize_slots(changed, {**bodies, key: 'modified'}, targets, sites)
                self.assertEqual(changed['part'], src)
            for target in targets:
                specialize_slots(changed, bodies, {target}, sites)
                specialize_slots(changed, bodies, targets, {'002362C1': [target]})
                self.assertEqual(changed['part'], src)
            specialize_slots(changed, bodies, targets, sites)
            code = changed['part']
            self.assertLess(code.index('X86_PUSHL'), code.index('ctx.last_icall'))
            self.assertIn('else { fallback(); }', code)
            self.assertLess(code.index('goto loc_0023631D'), code.index('loc_002362D8:'))

    def test_array_requires_both_verified_callbacks(self):
        entry = declaration('sub_00011674') + ' {\nreturn ctx.esp;\n}'
        targets = {'00188D91', '0022FFB5'}
        sites = {'00011686': sorted(targets)}
        bodies = {key: key for key in targets | {'00011674'}}
        hashes = {key: hashlib.sha256(body.encode()).hexdigest() for key, body in bodies.items()}
        with patch('pass_esp.ARRAY_BODIES', hashes):
            for key in bodies:
                changed = {'part': entry}
                specialize_array(changed, {**bodies, key: 'different'}, targets, sites)
                self.assertEqual(changed['part'], entry)
            for target in targets:
                changed = {'part': entry}
                specialize_array(changed, bodies, targets - {target}, sites)
                specialize_array(changed, bodies, targets, {'00011686': [target]})
                self.assertEqual(changed['part'], entry)
            specialize_array(changed, bodies, targets, sites)
            self.assertIn('if (ConstructArray(ctx, base, sp)) return ctx.esp;', changed['part'])

    def test_material_call_guards(self):
        target = 'sub_0017A9E6'
        mapping = b'{0x17A9E6u, sub_0017A9E6},\nconst uint32_t X86Continuations[] = {\n};'
        sites = {'00178D48': ['0017A9E6'], '001C53D7': ['0017A9E6']}
        profile = dict(mapping_sha256=hashlib.sha256(mapping).hexdigest(), inline=[], sites=sites)
        dispatch = 'x86_icall_site(ctx, base, t, &x86_icache[1]);'
        files = {'target': function(target, '    return;')}
        for pc, caller in zip(sites, ('00178D32', '001C539B')):
            files[pc] = function('sub_' + caller, f'// {pc} call [eax]\n'
                                 'X86_PUSHL(123); { ctx.eax = x86_eax; ' + dispatch + ' }')
        hashes = {name[4:]: hashlib.sha256(body.encode()).hexdigest()
                  for source in files.values() for name, body in BODY.findall(source)}
        with patch('pass_esp.MATERIAL_BODIES', hashes):
            changed = files.copy()
            self.assertEqual(guard_indirect(files, changed, {target}, mapping, profile), {target})
            for pc, bp, di in [('00178D48', 'ctx.ebp', 'x86_edi'), ('001C53D7', 'x86_ebp', 'ctx.edi')]:
                self.assertIn('X86_MEM32(x86_esp - 4) = ' + bp, changed[pc])
                self.assertIn('X86_MEM32(x86_esp - 12) = ' + di, changed[pc])
                self.assertIn(dispatch, changed[pc])
            for weak, key in [(set(), None), ({target}, 'target'), ({target}, '00178D48')]:
                inputs = files.copy()
                if key:
                    inputs[key] = inputs[key].replace('ctx.esp;', 'ctx.esp; /* changed */')
                changed = inputs.copy()
                self.assertEqual(guard_indirect(inputs, changed, weak, mapping, profile), set())
                for pc in sites:
                    self.assertNotIn('X86_MEM32(x86_esp - 4)', changed[pc])
                    self.assertIn(dispatch, changed[pc])

    def test_mismatch_stops_only_the_profiled_game(self):
        profile = {'mapping_sha256': 'a', 'fresh_mapping_sha256': 'b', 'hot_sha256': 'c'}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'x86_func_mapping.cpp').write_bytes(b'other')
            source = root / 'sc3.toml'
            self.assertFalse(check(root, profile, source))
            source.write_text('[xbe]\ntitle = 0x55530038\nentry = 0x1000\n')
            self.assertFalse(check(root, profile, source))
            source.write_text('[xbe]\ntitle = 0x55530038\nentry = 0x2D0CD\n')
            with self.assertRaises(SystemExit):
                check(root, profile, source)
            self.assertFalse(check(root, profile, source, allow_custom=True))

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
            profile['folded_hot_sha256'] = sha(hashlib.sha256(b'folded').digest())
            body.write_bytes(b'body')
            self.assertFalse(matches(root, profile, folded_only=True))
            body.write_bytes(b'folded')
            self.assertTrue(matches(root, profile, folded_only=True))
            self.assertTrue(matches(root, profile))
            body.write_bytes(b'edited')
            self.assertFalse(matches(root, profile))
            body.unlink()
            self.assertFalse(matches(root, profile))

    def test_mesh_method_guards(self):
        targets = MESH_TARGETS | set(MESH_DRAW)
        entries = ''.join(f'{{0x{t}u, sub_{t}}},\n' for t in sorted(targets))
        mapping = (entries + 'const uint32_t X86Continuations[] = {\n};').encode()
        profile = dict(mapping_sha256=hashlib.sha256(mapping).hexdigest(), inline=[], sites={})
        files = fixture(CALL)
        weak = {'sub_' + t for t in targets}
        with self.assertRaisesRegex(ValueError, 'unexpected SC3 mesh'):
            guard_indirect(files, files.copy(), weak, mapping, profile, mesh_submit=True)
        weak -= {"sub_" + pc for pc in MESH_DRAW}
        with patch('pass_esp.MESH_BODIES', {}):
            for target in weak:
                with self.assertRaisesRegex(ValueError, 'override'):
                    guard_indirect(files, files.copy(), weak - {target}, mapping, profile, mesh_submit=True)
        for t in targets:
            data = mapping.replace(b'};', f'0x{t}u,}};'.encode())
            profile['mapping_sha256'] = hashlib.sha256(data).hexdigest()
            with self.assertRaisesRegex(ValueError, 'unique'):
                guard_indirect(files, files.copy(), weak, data, profile, mesh_submit=True)

    def test_mesh_body_guards(self):
        with self.assertRaisesRegex(ValueError, 'unsupported native mesh binding'):
            native_sections({}, {}, {'sub_' + t for t in MESH_DRAW})
        with patch('pass_esp.MESH_DRAW', {'00010000': (hashlib.sha256(b'body').hexdigest(), 'fn')}):
            with self.assertRaisesRegex(ValueError, 'binding'):
                native_sections({}, {'00010000': 'body'}, set())
            with self.assertRaisesRegex(ValueError, 'missing or duplicated'):
                native_sections({}, {'00010000': 'body'}, {NAME})
            with self.assertRaisesRegex(ValueError, 'private entry'):
                native_sections({'a.cpp': HEADER + function(NAME, 'reg_' + NAME + '(ctx,base,sp);')},
                                {'00010000': 'body'}, {NAME})
            files = fixture()
            native_sections(files, {'00010000': 'body'}, {NAME})
            self.assertIn('fn(ctx, base);', files['a.cpp'])
            self.assertIn('X86_WEAK_ALIAS(sub_00010000, __imp__sub_00010000)', files['a.cpp'])

    def test_build_selection(self):
        switch = Path(__file__).resolve().parents[1]
        script = (switch / 'build.sh').read_text()
        block = script[script.index('stack_fold=${CT_STACK_FOLD'):script.index('if [ "$hot_calls" = 1 ]; then')]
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

            def check(expected, flags='', mesh='0', stack='0', narrow='0', submit='0', hot='1'):
                env = dict(os.environ, REPO=tmp, GEN=tmp, IMAGE='sc3', COMMON=flags,
                           MESH_CULL=mesh, MESH_SUBMIT=submit, CT_HOT=hot, CT_STACK_FOLD=stack, CT_NARROW_CALLS=narrow)
                result = subprocess.run(['bash', '-ec', block + 'echo "$hot_calls"'],
                                        env=env, capture_output=True, text=True)
                if expected is None:
                    self.assertNotEqual(result.returncode, 0)
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout.splitlines()[-1], expected)

            check('1')
            check('1', mesh='1')
            check('1', narrow='1')
            check(None, '-DXBE_CHECK_GUEST_ABI=1', narrow='1')
            check(None, '-DX86_ICALL_STATS', narrow='1')
            check(None, submit='1')
            check(None, stack='1')
            check(None, stack='2')
            check(None, stack='yes')
            profile = json.loads(config.read_text())
            profile['folded_hot_sha256'] = profile['hot_sha256']
            config.write_text(json.dumps(profile))
            check('1', submit='1')
            check(None, submit='1', narrow='1')
            check(None, submit='1', hot='0')
            check(None, '-DXBE_CHECK_GUEST_ABI=1', submit='1')
            check(None, '-DX86_ICALL_STATS', submit='1')
            check('1', stack='1')
            check('1', stack='2', mesh='1')
            check(None, '-DXBE_CHECK_GUEST_ABI=1', stack='1')
            check(None, '-DX86_ICALL_STATS', stack='2')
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
