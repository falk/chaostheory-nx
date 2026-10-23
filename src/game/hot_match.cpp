// sc3.xbe's wildcard match of two wide strings, which a level load runs against every package name (0.7 s of the
// load translated). '*' takes any run, letters compare by the game's own upper case (ASCII and Latin-1, 0xFE and up as
// they are), '\' as '/'. cdecl, nonzero when they match.
//   sub_0001F972  match(pattern, name)
#ifdef CT_IMAGE_SC3
#include "cpu/x86_ops.h"

namespace {

uint16_t Fold(uint16_t c) {
    if (c == '\\') return '/';
    return c > 0x60 && (c < 0x7B || c > 0xDF) && c < 0xFE ? uint16_t(c - 0x20) : c;
}

bool Match(const uint16_t* p, const uint16_t* s) {
    for (;; p++, s++) {
        uint16_t c = *p;
        if (c == '*') {
            for (;; s++) {
                if (Match(p + 1, s)) return true;
                if (!*s) return false;
            }
        }
        if (Fold(*s) != Fold(c)) return false;
        if (!c) return true;
    }
}

}  // namespace

X86_FUNC(sub_0001F972) {
    const uint32_t pattern = X86_MEM32(ctx.esp + 4), name = X86_MEM32(ctx.esp + 8);
    ctx.eax = Match(X86_PTR(const uint16_t, pattern), X86_PTR(const uint16_t, name)) ? 1 : 0;
    ctx.esp += 4;
}

#endif  // CT_IMAGE_SC3
