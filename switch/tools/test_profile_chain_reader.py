import unittest
from profile_chains import parse, select


def block(start=0, end=3, dropped=0):
    return (f'[63.1] profchains: begin thread=14 start={start} end={end} accepted=3 dropped={dropped} paths=2\n'
            'profchains: C 30,20,10 2\nprofchains: C 30,FFFFFFFF,10 1\n'
            'profchains: end thread=14\n')


class ChainReader(unittest.TestCase):
    def test_accounting_paths_and_intervals(self):
        a = parse(block()+block(3,6))
        selected, paths = select(a, 1)
        self.assertEqual(sum(paths.values()), 3)
        self.assertEqual(paths[0x30,0xffffffff,0x10], 1)
        self.assertEqual(selected[0]['start'], 3)

    def test_incomplete_tail_and_epoch_reset(self):
        a = parse(block()+block(3,6).rsplit('profchains: end',1)[0])
        self.assertEqual(len(a), 1)
        a = parse(block()+block())
        self.assertEqual(len(a), 1)
        self.assertEqual(a[0]['epoch'], 1)

    def test_reject_corrupt_export(self):
        for text in (block().replace('accepted=3','accepted=4'),
                     block().replace('paths=2','paths=3'),
                     block().replace('C 30,FFFFFFFF,10 1','C 30,20,10 1'),
                     block().replace('C 30,20,10 2','C 30,20,10 1')):
            with self.assertRaises(ValueError): parse(text)

    def test_reject_overflow_and_missing_interval(self):
        with self.assertRaisesRegex(ValueError, 'overflow'):
            select(parse(block(end=4,dropped=1)),0)
        with self.assertRaisesRegex(ValueError, 'gap'):
            select(parse(block()+block(4,7)),0)

    def test_deep_path_fragments_and_transport_truncation(self):
        path = list(range(0x1000, 0x1082))
        lines = ['profchains: begin thread=14 start=0 end=3 accepted=3 dropped=0 paths=1',
                 'profchains: B id=0 samples=3 nodes=130']
        for first in range(0,len(path),40):
            part = ','.join(f'{x:X}' for x in path[first:first+40])
            lines.append(f'profchains: F id=0 at={first} path={part}')
        lines += ['profchains: Z id=0', 'profchains: end thread=14']
        text = '\n'.join(lines)
        self.assertEqual(parse(text)[0]['paths'][tuple(path)], 3)
        self.assertTrue(all(len(line) < 512 for line in lines))
        for bad in ('\n'.join(line for line in lines if 'at=40 ' not in line),
                    text.replace('profchains: Z id=0\n',''),
                    text.replace('nodes=130','nodes=131')):
            with self.assertRaises(ValueError): parse(bad)


if __name__ == '__main__':
    unittest.main()
