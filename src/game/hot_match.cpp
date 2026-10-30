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
    // Retry only the suffix after the latest star. Earlier stars already matched
    // their prefixes; recursively retrying all of them makes failed matches
    // exponential. No recursion or allocations, including a long run of stars.
    const uint16_t* after_star = nullptr;
    const uint16_t* retry = nullptr;
    while (*s) {
        if (*p == '*') {
            do { ++p; } while (*p == '*');
            if (!*p) return true;
            after_star = p;
            retry = s;
        } else if (Fold(*s) == Fold(*p)) {
            ++p;
            ++s;
        } else if (after_star) {
            p = after_star;
            s = ++retry;
        } else {
            return false;
        }
    }
    while (*p == '*') ++p;
    return !*p;
}

}  // namespace

X86_FUNC(sub_0001F972) {
    const uint32_t pattern = X86_MEM32(ctx.esp + 4), name = X86_MEM32(ctx.esp + 8);
    ctx.eax = Match(X86_PTR(const uint16_t, pattern), X86_PTR(const uint16_t, name)) ? 1 : 0;
    ctx.esp += 4;
}

#endif  // CT_IMAGE_SC3
