import unittest

from profile_scope import measure


class ScopeTest(unittest.TestCase):
    def test_nested_and_recursive(self):
        stacks = ['root;reg_sub_0019651E;__imp__sub_00269BD9 3',
                  'root;sub_00269BD9;sub_00269BD9;draw 4',
                  'root;sub_00269BD9_suffix 10']
        self.assertEqual(measure(stacks, ['0019651e', '0x00269bd9', 'missing']),
                         (17, 3, {'draw': 4}, {'missing'}))

    def test_demangled(self):
        name = 'void draw(int, int)'
        self.assertEqual(measure(['root;' + name + ' 2'], [name]), (2, 2, {}, set()))

    def test_invalid(self):
        for stacks in [[], ['root 0'], ['root -1'], ['root']]:
            with self.assertRaises(ValueError):
                measure(stacks, ['root'])


if __name__ == '__main__':
    unittest.main()
