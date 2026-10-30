#!/usr/bin/env python3
import copy
import hashlib
from pathlib import Path
import tempfile
import unittest
from sample_profile import convert


class SampleProfile(unittest.TestCase):
    def test_format_counts_discriminator_and_rejections(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)/'x86_recomp.0.cpp'
            source.write_text('X86_FUNC(__imp__sub_00011000) {\n\tuint32_t a = ctx.eax;\n'
                              '\t// 00011000 mov eax, ecx\n\tctx.eax = ctx.ecx;\n}\n')
            report = dict(source_sha256={str(source):hashlib.sha256(source.read_bytes()).hexdigest()},
                          samples=26, elf_sha256='test', pcs=[
                              dict(pc=1, samples=3, category='generated entry', function='__imp__sub_00011000', location=f'{source}:2'),
                              dict(pc=2, samples=7, category='generated body', function='sub_00011000', location=f'{source}:4'),
                              dict(pc=3, samples=11, category='generated body', function='sub_00011000', location=f'{source}:4 (discriminator 2)'),
                              dict(pc=4, samples=5, category='other native/runtime', function='native', location=None)])
            text, meta = convert(report)
            self.assertEqual(text,'__imp__sub_00011000:21:3\n 1: 3\n 3: 7\n 3.2: 11\n')
            self.assertEqual((meta['functions'],meta['generated_samples'],meta['ignored_samples']), (1,21,5))
            for field, value in [('location',f'{source}:99'),('location',f'{source}:0'),
                                 ('function','sub_00012000'),('samples',-1)]:
                bad = copy.deepcopy(report);bad['pcs'][0][field]=value
                with self.assertRaises(ValueError):convert(bad)
            bad = copy.deepcopy(report);bad['samples']+=1
            with self.assertRaises(ValueError):convert(bad)
            source.write_text(source.read_text()+'// changed\n')
            with self.assertRaisesRegex(ValueError,'hash mismatch'):convert(report)


if __name__ == '__main__':
    unittest.main()
