#include "game/hot_paths.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

X86_EXTERN_FUNC(sub_000A1C15);
X86_EXTERN_FUNC(sub_0001F972);
X86_EXTERN_FUNC(reference_add_unique);

namespace {
constexpr uint32_t kNewData = 0x10000;
uint32_t growths;

[[noreturn]] void Fail(const char* what, int case_id) {
    std::fprintf(stderr, "%s: case %d\n", what, case_id);
    std::abort();
}

uint16_t Fold(uint16_t c) {
    if (c == '\\') return '/';
    return c > 0x60 && (c < 0x7B || c > 0xDF) && c < 0xFE ? uint16_t(c - 0x20) : c;
}

// Original recursive matcher, restricted to small cases so the reference itself
// cannot get stuck exploring an exponential number of suffixes.
bool ReferenceMatch(const char16_t* p, const char16_t* s) {
    for (;; ++p, ++s) {
        const uint16_t c = *p;
        if (c == '*') {
            for (;; ++s) {
                if (ReferenceMatch(p + 1, s)) return true;
                if (!*s) return false;
            }
        }
        if (Fold(*s) != Fold(c)) return false;
        if (!c) return true;
    }
}

bool Match(const std::u16string& p, const std::u16string& s) {
    std::vector<uint8_t> mem(0x1000);
    uint8_t* base = mem.data();
    std::memcpy(base + 0x100, p.c_str(), (p.size() + 1) * 2);
    std::memcpy(base + 0x500, s.c_str(), (s.size() + 1) * 2);
    X86Context ctx{};
    ctx.esp = 0xE00;
    X86_MEM32(ctx.esp + 4) = 0x100;
    X86_MEM32(ctx.esp + 8) = 0x500;
    sub_0001F972(ctx, base);
    assert(ctx.esp == 0xE04);
    return ctx.eax != 0;
}

void TestMatch(std::mt19937& rng) {
    constexpr char16_t chars[] = u"aAbB/\\*?\u00e0\u00c0\u00fe\u00de";
    for (int c = 0; c < 60000; ++c) {
        std::u16string p, s;
        const unsigned pn = rng() % 10, sn = rng() % 10;
        for (unsigned i = 0; i < pn; ++i) p += chars[rng() % (std::size(chars) - 1)];
        for (unsigned i = 0; i < sn; ++i) s += chars[rng() % (std::size(chars) - 1)];
        if (Match(p, s) != ReferenceMatch(p.c_str(), s.c_str())) Fail("wildcard", c);
    }
    assert(Match(u"", u""));
    assert(Match(u"**", u""));
    assert(!Match(u"?", u""));
    assert(Match(u"a\\b*", u"A/Bfile"));
    std::u16string p;
    for (int i = 0; i < 100; ++i) p += u"*a";
    p += u'b';
    assert(!Match(p, std::u16string(200, u'a')));
    assert(Match(std::u16string(200, u'*'), u""));
    std::puts("wildcard: 60000 differential cases and adversarial patterns passed");
}

void TestFind(std::mt19937& rng) {
    // Place the array right against an inaccessible page to catch SIMD overreads.
    const size_t page = size_t(sysconf(_SC_PAGESIZE));
    auto* mem = static_cast<uint8_t*>(mmap(nullptr, page * 2, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(mem != MAP_FAILED);
    assert(mprotect(mem + page, page, PROT_NONE) == 0);
    for (int n = 0; n <= 256; ++n) {
        for (int alignment = 0; alignment < 16; ++alignment) {
            uint8_t* p = mem + page - n * 4 - alignment;
            for (int target = -1; target < n; ++target) {
                for (int i = 0; i < n; ++i) {
                    const uint32_t v = i == target || (target >= 0 && i == n - 1) ? 0xFEED1234u : rng() & 0xFFFF;
                    std::memcpy(p + 4 * i, &v, 4);
                }
                const int expected = target < 0 ? n : target;
                if (hot::Find32(p, n, 0xFEED1234u) != expected) Fail("Find32", n * 16 + alignment);
            }
        }
    }
    assert(munmap(mem, page * 2) == 0);
    std::puts("Find32: every lane/tail, duplicate first matches, unaligned and guard-page cases passed");
}

void TestAdd(std::mt19937& rng) {
    constexpr uint32_t e = 0x18000, arr = 0x1000;
    for (int c = 0; c < 12000; ++c) {
        std::vector<uint8_t> mem(0x20000, 0xA5);
        uint8_t* base = mem.data();
        X86Context start{};
        start.eax = rng(); start.ecx = arr; start.edx = rng(); start.ebx = rng();
        start.esi = rng(); start.edi = rng(); start.ebp = rng(); start.esp = e;
        start.cf = 1; start.pf = 1; start.df = rng() & 1;
        const int32_t n = int32_t(rng() % 257);
        const uint32_t data = c % 7 == 0 ? e - 0x1000 : 0x4000 + (rng() & 15);
        uint32_t at = 0x2000;
        if (c % 11 == 0) at = e - 4;
        else if (c % 11 == 1) at = e - 8;
        else if (c % 11 == 2) at = e - 12;
        else if (c % 11 == 3) at = e - 16;
        else if (c % 11 == 4) at = arr + 4;
        else if (c % 11 == 5 && n) at = data + 4 * (rng() % uint32_t(n));
        for (int32_t i = 0; i < n; ++i) X86_MEM32(data + 4 * i) = rng() & 31;
        X86_MEM32(arr) = data;
        X86_MEM32(arr + 4) = uint32_t(n);
        X86_MEM32(arr + 8) = uint32_t(n + (c % 2 ? 0 : 1));
        if (at == 0x2000) X86_MEM32(at) = c % 3 ? rng() & 31 : 0x12345678;
        X86_MEM32(e) = 0xC0DE;
        X86_MEM32(e + 4) = at;
        auto ref_mem = mem;
        X86Context candidate = start, reference = start;
        growths = 0;
        sub_000A1C15(candidate, base);
        const uint32_t candidate_growths = growths;
        growths = 0;
        reference_add_unique(reference, ref_mem.data());
        if (std::memcmp(&candidate, &reference, sizeof candidate) || mem != ref_mem || candidate_growths != growths) {
            auto* a = reinterpret_cast<const uint32_t*>(&candidate);
            auto* b = reinterpret_cast<const uint32_t*>(&reference);
            for (size_t i = 0; i < sizeof candidate / 4; ++i)
                if (a[i] != b[i]) std::fprintf(stderr, "ctx[%zu] %08x != %08x\n", i, a[i], b[i]);
            Fail("AddUnique vs generated guest (context, full memory, growth calls)", c);
        }
    }
    std::puts("AddUnique: 12000 generated-code differential cases, hits/misses/growth/aliases passed");
}
}  // namespace

// The emitted append/growth bodies run unchanged. Only the allocator boundary is
// replaced: it moves storage, marks the old storage, and clobbers volatile regs.
X86_FUNC(sub_0001184E) {
    ++growths;
    const uint32_t arr = ctx.ecx, old = X86_MEM32(arr), count = X86_MEM32(arr + 4) - 1;
    assert(count <= 256);
    std::memmove(base + kNewData, base + old, count * 4);
    std::memset(base + old, 0xDD, count * 4);
    X86_MEM32(arr) = kNewData;
    ctx.eax = 0x87654321;
    ctx.ecx = 0xABCDEF;
    ctx.edx = 0x13579;
    ctx.esp += 8;
}

void x86_trap(X86Context&, uint32_t, const char*) { std::abort(); }

int main() {
    std::mt19937 rng(0xA57);
    TestMatch(rng);
    TestFind(rng);
    TestAdd(rng);
}
