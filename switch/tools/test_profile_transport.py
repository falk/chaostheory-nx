"""Exercise the actual console codecs against the host reader and writer."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from profile_chains import parse
from prof_sym import table


class Transport(unittest.TestCase):
    def test_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            tools = Path(__file__).resolve().parent
            exe = d / 'transport'
            subprocess.run(['c++', '-std=c++20', '-I', tools.parent / 'headless',
                            tools / 'test_profile_transport.cpp', '-lz', '-o', exe], check=True)
            data = '100 T __imp__sub_12345678\n100 t sub_12345678\n120 T ct_prof_anchor\n'
            self.assertEqual(table(data.splitlines())[2], b'sub_12345678\0ct_prof_anchor\0')
            nm = d / 'devkitA64/bin/aarch64-none-elf-nm'
            nm.parent.mkdir(parents=True)
            nm.write_text("#!/bin/sh\nprintf '%s' '" + data + "'\n")
            nm.chmod(0o755)
            for args in ([], ['--compress']):
                target = d / 'symbols'
                subprocess.run(['python3', tools / 'prof_sym.py', *args, 'fixture.elf', target],
                               env=dict(os.environ, DEVKITPRO=tmp), check=True)
                lines = subprocess.check_output([exe, target], text=True).splitlines()
                self.assertTrue(all(len(line) < 512 for line in lines))
                target.write_bytes(target.read_bytes()[:-1])
                subprocess.run([exe, target, 'truncated'], check=True)
            def decode(rows):
                return parse('profchains: begin thread=14 start=0 end=3 accepted=3 dropped=0 paths=2\n'
                             + '\n'.join(rows) + '\nprofchains: end thread=14')[0]['paths']
            path = tuple(range(0xffffffff, 0xffffffff-258, -1))
            self.assertEqual(decode(lines), {path: 2, path[:-1]: 1})
            for bad in (lines[1:], lines[::-1], [lines[0][:-1], *lines[1:]],
                        ['profchains: D 0 1,2,1;0,1,2;.']):
                with self.assertRaises(ValueError):
                    decode(bad)


if __name__ == '__main__':
    unittest.main()
