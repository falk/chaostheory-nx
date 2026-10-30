#!/usr/bin/env python3
import unittest
from arm_origins import trace


class Origins(unittest.TestCase):
    def run_code(self, rows, roots=None):
        code = [(4*i, op, operands) for i, (op, operands) in enumerate(rows)]
        return trace(code, roots or {'base': [(0, 1000, 'x20')]}, {pc for pc, _, _ in code})

    def test_derived_load_and_overwrite(self):
        result = self.run_code([('add', 'x9, x20, w0, uxtw'), ('ldr', 'x9, [x9, #16]'), ('ldr', 'w1, [x9]')])
        self.assertEqual(result[4], 'base')
        self.assertIsNone(result[8])

    def test_truncation(self):
        result = self.run_code([('mov', 'x9, x20'), ('mov', 'w9, w9'), ('ldr', 'w1, [x9]')])
        self.assertIsNone(result[8])

    def test_call_resets_aliases(self):
        result = self.run_code([('mov', 'x9, x20'), ('bl', '100 <callee>'), ('ldr', 'w1, [x9]'), ('ldr', 'w1, [x20]')])
        self.assertIsNone(result[8])
        self.assertEqual(result[12], 'base')

    def test_backedge_target_resets_preheader_alias(self):
        result = self.run_code([('mov', 'x9, x20'), ('ldr', 'w1, [x9]'), ('mov', 'x9, x0'), ('b', '4 <loop>')])
        self.assertIsNone(result[4])

    def test_forward_join_resets_alias(self):
        result = self.run_code([('b.eq', 'c <join>'), ('mov', 'x9, x20'), ('nop', ''), ('ldr', 'w1, [x9]')])
        self.assertIsNone(result[12])

    def test_compare_and_store_preserve_source(self):
        result = self.run_code([('mov', 'x9, x20'), ('cmp', 'x9, x0'), ('str', 'x9, [sp]'), ('ldr', 'w1, [x9]')])
        self.assertEqual(result[12], 'base')

    def test_pair_load_and_store_status_kill_destinations(self):
        for instruction in [('ldp', 'x0, x9, [sp]'), ('stxr', 'w9, x0, [x1]')]:
            result = self.run_code([('mov', 'x9, x20'), instruction, ('ldr', 'w1, [x9]')])
            self.assertIsNone(result[8])

    def test_computed_jump_and_exception_decline_inference(self):
        for instruction in [('br', 'x0'), ('bl', '100 <__cxa_begin_catch>')]:
            self.assertEqual(self.run_code([('mov', 'x9, x20'), ('ldr', 'w1, [x9]'), instruction]), {})

    def test_unknown_opcode_invalidates(self):
        result = self.run_code([('mov', 'x9, x20'), ('unknown', ''), ('ldr', 'w1, [x9]')])
        self.assertIsNone(result[8])

    def test_stack_address(self):
        result = self.run_code([('add', 'x9, sp, #32'), ('ldr', 'w1, [x9]')])
        self.assertEqual(result[4], 'host')

    def test_ambiguous_root(self):
        result = self.run_code([('mov', 'x9, x20'), ('ldr', 'w1, [x9]')],
                               {'ctx': [(0, 1000, 'x20')], 'base': [(0, 1000, 'x20')]})
        self.assertIsNone(result[4])


if __name__ == '__main__':
    unittest.main()
