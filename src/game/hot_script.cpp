// Native forms of sc3.xbe's UnrealScript stepping and field iteration, near the top of a mission profile. Step's cost
// was mostly the generic indirect call: the dispatch table holds a host function per guest code byte (tens of
// megabytes), so looking up a native's function missed the cache on most calls. Here each of the 256 GNatives slots
// keeps the guest target it last saw and that target's host function (the table is fixed once built), so the lookup
// is one load from a 2 KB table; a slot whose target changed is looked up again. Everything the guest sees is the
// original's: the pushes, the code pointer, ecx and edx at the call, last_icall, and the native's own results.
//   sub_00037FE4  thiscall FFrame, (Object, Result), ret 8: FFrame::Step, GNatives[*Code++](Object, this, Result)
//   sub_00039017  thiscall it: TFieldIterator<UProperty>::operator++: the next field (field +0x2C) that IsA the
//                 class sub_00037D32 returns (UProperty's, made once), going up to the inherited struct (virtual
//                 +0x70) and its first field (+0x34) at the end of each; UObject::IsA (sub_000126AB) inlined
#ifdef CT_IMAGE_SC3
#include "game/hot_paths.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_00037FE4);
X86_EXTERN_FUNC(__imp__sub_00039017);

namespace {

constexpr uint32_t kNatives = 0x582248;     // GNatives[256]
constexpr uint32_t kPropertyClass = 0x5CD62C;  // UProperty::StaticClass's cached class

// the guest target a slot last called (high half) and its host function as an offset from Anchor (low half; 0: none)
std::atomic<uint64_t> g_slots[256];

void Anchor(X86Context&, uint8_t*) {}

// the host function x86_icall_fast would call for t, else null (x86_icall then)
inline X86Func* Lookup(uint32_t t) {
    const uint32_t i = t - x86_icall_lo;
    if (i >= x86_icall_count) return nullptr;
    const uintptr_t f = reinterpret_cast<uintptr_t>(x86_icall_table[i]);
    return f && !(f & 1) ? reinterpret_cast<X86Func*>(f) : nullptr;
}

#ifdef CT_VERIFY_HOT
std::atomic<uint64_t> g_checked{0}, g_wrong{0};
#endif

// GNatives[n] called as x86_icall_fast calls it, its host function from the slot when the target is the same
inline void CallNative(X86Context& ctx, uint8_t* base, uint32_t n, uint32_t t) {
    const uint64_t v = g_slots[n].load(std::memory_order_relaxed);
    X86Func* f;
    if (uint32_t(v >> 32) == t && uint32_t(v)) {
        f = reinterpret_cast<X86Func*>(reinterpret_cast<uintptr_t>(&Anchor) + int64_t(int32_t(uint32_t(v))));
    } else {
        f = Lookup(t);
        if (!f) {
            x86_icall(ctx, base, t);
            return;
        }
        const int64_t off = int64_t(reinterpret_cast<uintptr_t>(f)) - int64_t(reinterpret_cast<uintptr_t>(&Anchor));
        if (off != 0 && off == int64_t(int32_t(off)))
            g_slots[n].store(uint64_t(t) << 32 | uint32_t(int32_t(off)), std::memory_order_relaxed);
    }
#ifdef CT_VERIFY_HOT
    const uint64_t c = ++g_checked;
    if (f != Lookup(t) && ++g_wrong <= 8) LOGI("verify sub_00037FE4: native %02X target %08X: wrong host function", n, t);
    if ((c & (c - 1)) == 0 && c >= 1024)
        LOGI("verify sub_00037FE4: %llu dispatches compared, %llu wrong", (unsigned long long)c,
             (unsigned long long)g_wrong.load());
#endif
    ctx.last_icall = t;
    f(ctx, base);
}

void Step(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, frame = ctx.ecx, code = X86_MEM32(frame + 0x0C), n = X86_MEM8(code);
    X86_MEM32(e - 4) = X86_MEM32(e + 8);
    X86_MEM32(frame + 0x0C) = code + 1;
    X86_MEM32(e - 8) = frame;
    ctx.ecx = X86_MEM32(e + 4);
    const uint32_t t = X86_MEM32(kNatives + n * 4);
    X86_MEM32(e - 12) = 0x37FFEu;
    ctx.eax = code + 1;
    ctx.edx = n;
    ctx.esp = e - 12;
    CallNative(ctx, base, n, t);
    ctx.esp += 12;
}

#ifdef CT_VERIFY_HOT
hot::PathCounts g_paths{{}, {"field", "next struct", "end", "class not made: the original"}};
#endif

void NextField(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, esi = ctx.esi, edi = ctx.edi, cls = X86_MEM32(kPropertyClass);
    uint32_t it = ctx.ecx;
    if (X86_MEM32(it) && !cls) {
        HOT_PATH(g_paths, 3);
        __imp__sub_00039017(ctx, base);
        return;
    }
    X86_MEM32(e - 4) = esi;
    if (!X86_MEM32(it)) {
        ctx.esp = e + 4;
        return;
    }
    X86_MEM32(e - 8) = edi;
    for (;;) {
        for (uint32_t f; (f = X86_MEM32(it + 4)) != 0;) {
            // sub_00037D32's return address, then its result pushed over it for IsA
            X86_MEM32(e - 12) = cls;
            X86_MEM32(e - 16) = 0x39032u;
            uint32_t c = X86_MEM32(f + 0x24);
            while (c && c != cls) c = X86_MEM32(c + 0x28);
            if (c) {
                HOT_PATH(g_paths, 0);
                ctx.eax = 1;
                ctx.ecx = f;
                ctx.edi = edi;
                ctx.esi = esi;
                ctx.esp = e + 4;
                return;
            }
            ctx.eax = X86_MEM32(f + 0x2C);
            X86_MEM32(it + 4) = ctx.eax;
            ctx.edi = f;
        }
        HOT_PATH(g_paths, 1);
        // the target in a plain uint32_t: devkitA64's GCC 16 fails on an argument of the unaligned load's type
        const uint32_t s = X86_MEM32(it), vt = X86_MEM32(s), target = X86_MEM32(vt + 0x70);
        X86_MEM32(e - 12) = 0x39049u;
        ctx.ecx = s;
        ctx.eax = vt;
        ctx.esi = it;
        ctx.esp = e - 12;
        x86_icall_fast(ctx, base, target);
        it = ctx.esi;
        const uint32_t up = ctx.eax;
        X86_MEM32(it) = up;
        if (up) {
            ctx.eax = X86_MEM32(up + 0x34);
            X86_MEM32(it + 4) = ctx.eax;
        }
        if (!X86_MEM32(it)) {
            HOT_PATH(g_paths, 2);
            ctx.edi = X86_MEM32(ctx.esp);
            ctx.esi = X86_MEM32(ctx.esp + 4);
            ctx.esp += 12;
            return;
        }
    }
}

}  // namespace

X86_FUNC(sub_00037FE4) { Step(ctx, base); }

#ifndef CT_VERIFY_HOT
X86_FUNC(sub_00039017) { NextField(ctx, base); }
#else
X86_FUNC(sub_00039017) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0x40, 0x48);
    ranges.Add(ctx.ecx, 8);
    hot::VerifyAll("sub_00039017", ctx, base, NextField, __imp__sub_00039017, ranges, calls, bad, &g_paths);
}
#endif
#endif  // CT_IMAGE_SC3
