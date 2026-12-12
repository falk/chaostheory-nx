"""Generated source mapping for the Switch ESP calling convention."""
from pathlib import Path
import tempfile
import unittest

from prof_regions import guest_anchors, region_table


class GeneratedRegions(unittest.TestCase):
    def test_definitions_and_wrappers(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'x86_recomp.hot.0.cpp'
            path.write_text("""extern "C" uint32_t reg_sub_00123456(X86Context& ctx);
static inline __attribute__((always_inline)) uint32_t local_sub_00123457(X86Context& ctx) {
    // 00123457 mov eax, ecx
    ctx.eax = ctx.ecx;
}
extern "C" __attribute__((noinline,visibility("hidden"))) uint32_t reg_sub_00123456(X86Context& ctx) {
    // 00123456 call 0x00123457
    local_sub_00123457(ctx);
}
X86_FUNC(__imp__sub_00123456) {
    (void)reg_sub_00123456(ctx);
}
X86_WEAK_ALIAS(sub_00123456, __imp__sub_00123456)
""")
            rows = region_table(path)
            self.assertIsNone(rows[1])
            self.assertEqual(rows[4][:3], ('sub_00123457', 0x123457, 'generated body'))
            self.assertEqual(rows[6][:3], ('sub_00123456', None, 'generated entry'))
            self.assertEqual(rows[8][:3], ('sub_00123456', 0x123456, 'generated direct call region'))
            self.assertEqual(rows[11][:3], ('sub_00123456', None, 'generated entry'))
            self.assertIsNone(rows[13])

    def test_distinct_elf_anchors(self):
        text = '+AA sub_00123456 +BB reg_sub_00123456 +CC __imp__sub_00123456'
        self.assertEqual(guest_anchors(text), {
            'sub_00123456': 0xAA, 'reg_sub_00123456': 0xBB, '__imp__sub_00123456': 0xCC})


if __name__ == '__main__':
    unittest.main()
