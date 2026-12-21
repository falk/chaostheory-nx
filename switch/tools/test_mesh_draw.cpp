#include "cpu/x86_ops.h"
#include <random>
static unsigned scanMode;
// Compare callback identity, order, registers and arguments before returning
// deterministic volatile registers to the caller. A state flush rebinds indices.
struct Call {
    unsigned target, eax, ecx, edx, esi, edi, esp, words[8];
};
static Call calls[2][2];
static unsigned count[2];

static void stub(X86Context &c, uint8_t *base, unsigned n, unsigned target) {
    if (count[scanMode] >= 2) __builtin_trap();
    auto &call = calls[scanMode][count[scanMode]++];
    call = {target, c.eax, c.ecx, c.edx, c.esi, c.edi, c.esp, {}};
    for (unsigned i = 0; i < 8; ++i) call.words[i] = X86_MEM32(c.esp + i * 4);
    c.eax = c.ecx ^ c.esi ^ target;
    c.ecx = c.eax * 3;
    c.edx = c.eax * 11;
    c.esp += n;
    if (target == 0x264604) X86_MEM32(0x4344c4) ^= 0x100;
}
#define sub_00264604(c, b) stub(c, b, 4, 0x264604)
#define sub_0042F500(c, b) stub(c, b, 16, 0x42f500)
#define sub_0027C3A1(c, b) stub(c, b, 4, 0x27c3a1)
#define sub_0027C4C2(c, b) stub(c, b, 4, 0x27c4c2)
#define x86_icall_site(c, b, t, x) indirect(c, b, t)
static void indirect(X86Context &, uint8_t *, unsigned);
// The driver supplies the translated originals and native replacements.
#include "draw_methods.inc"

static void indirect(X86Context &c, uint8_t *b, unsigned t) {
    c.last_icall = t;
    if (t == 0x269bd9)
        sub_00269BD9(c, b);
    else if (t == 0x278534)
        sub_00278534(c, b);
    else
        stub(c, b, t == 1 ? 24 : 12, t);
}
static uint8_t mem[2][0x550000];
static int check() {
    std::mt19937 r(232);
    void (*f[])(X86Context &, uint8_t *) = {sub_00269BD9, sub_0019651E, sub_001A1B95, sub_00278534,
                                            sub_001C5436};
    for (unsigned i = 0; i < 50000; i++) {
        unsigned k = i % 5;
        X86Context c[2] = {};
        auto base = mem[0];
        unsigned sp = 0x9000;
        for (unsigned a = 0; a < 0xa000; a += 4)
            X86_MEM32(a) = r();
        c[0].esp = sp;
        c[0].ecx = 0x100;
        c[0].edi = r();
        c[0].esi = r();
        c[0].eax = r();
        c[0].edx = r();
        X86_MEM32(sp + 4) = k == 0 ? 1 : 0x500;
        X86_MEM32(sp + 8) = 0x700;
        X86_MEM32(0x11c) = 0x800;
        X86_MEM32(0x120) = 1;
        X86_MEM32(0x500) = 0xa00;
        X86_MEM32(0xa48) = r() % 2 ? 1 : 0x269bd9;
        X86_MEM32(0x2a0) = X86_MEM32(0x6a0) = 0x2000;
        X86_MEM32(0x6c8c) = r() % 2 ? 0 : r();
        X86_MEM8(0x6788) = r() % 2;
        X86_MEM32(0x150) = X86_MEM32(0x550) = r() % 2;
        X86_MEM32(0x154) = X86_MEM32(0x554) = r() % 4;
        X86_MEM32(0x710) = 0;
        X86_MEM32(0x548) = 0xc00;
        X86_MEM32(0xc00) = 0xd00;
        X86_MEM32(0xd84) = 2;
        X86_MEM32(0x148) = 0xc00;
        X86_MEM32(0x110) = 0;
        X86_MEM32(0xabc) = r() % 2 ? 2 : 0x278534;
        memcpy(mem[1], base, 0xa000);
        c[1] = c[0];
        for (unsigned a : {0x53b7e8, 0x4344c4, 0x47e820, 0x47e824, 0x4de618, 0x4de60c}) {
            unsigned v = a == 0x53b7e8 ? r() % 2 : r();
            for (auto base : mem)
                X86_MEM32(a) = v;
        }
        for (scanMode = 0; scanMode < 2; scanMode++) {
            count[scanMode] = 0;
            f[k](c[scanMode], mem[scanMode]);
        }
        if (memcmp(mem[0] + 0x4344c4, mem[1] + 0x4344c4, 4) || memcmp(c, c + 1, sizeof c[0]) ||
            count[0] != count[1] || memcmp(calls[0], calls[1], count[0] * sizeof(Call)) ||
            memcmp(mem[0], mem[1], 0xa000))
            return k + 1;
    }
    return 0;
}
#ifdef ARM_TEST
extern "C" void _start() {
    int rc = check();
    asm volatile("mov w0,%w0; mov x8,93; svc 0" ::"r"(rc) : "x0", "x8");
    __builtin_unreachable();
}
#else
int main() { return check(); }
#endif
