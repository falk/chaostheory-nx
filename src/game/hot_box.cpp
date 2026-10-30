// Native forms of sc3.xbe's two bounding-box leaves of the visibility and collision code, each with the native leaf it
// calls inlined (src/game/hot_vec.cpp has them on their own): FBox::TransformBy runs FMatrix * FPlane on the box's
// eight corners, the tree walk takes the absolute dot product of its extent with every node's plane. The SSE steps
// are the generated code's own helpers in operand order (x86_mulps, x86_addss, sse_min ...); the stores, the
// registers, the x87 slots and the stack bytes the callees' frames leave are the original's (CT_VERIFY_HOT compares
// every call).
//   sub_0009F94E  thiscall box, (ret, M), ret 8: FBox::TransformBy: the corners x, y, z from Min or Max (z fastest)
//                 with w = 1 by sub_000719CE into a frame temporary, then the first one taken as the new box and the
//                 rest added by minss/maxss; the 28-byte FBox copied out by rep movsd; eax = ret, ecx = 0
//   sub_0017CEA7  cdecl (tree, node, point, extent, TArray<INT>* out): the leaves of a plane tree (nodes of 0x70 at
//                 tree+0x58: plane +0, back +0x28, front +0x2C, leaves +0x50/+0x54) that the box point +- extent
//                 touches, each added by TArray::AddUniqueItem (sub_000A1C15, called as the original calls it); the
//                 plane's pushout is |n.x*e.x| + |n.y*e.y| + |n.z*e.z| (sub_0017CC68, on the x87), the back side
//                 recursed into and the front side taken by the loop. A pushout that is NaN takes the real call.
//                 Under CT_VERIFY_HOT the out array first gets room for 256 more items (the game's FArray::Realloc)
//                 so that neither run reallocates it and the reference run appends to the same slots.
#ifdef CT_IMAGE_SC3
#include <cmath>

#include "game/hot_paths.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_0009F94E);
X86_EXTERN_FUNC(__imp__sub_0017CEA7);
X86_EXTERN_FUNC(sub_0017CC68);
X86_EXTERN_FUNC(sub_000A1C15);
#ifdef CT_VERIFY_HOT
X86_EXTERN_FUNC(sub_0001184E);
#endif

namespace {

#ifdef CT_VERIFY_HOT
hot::PathCounts g_paths{{}, {"box", "box to the original", "tree node", "tree NaN pushout", "tree leaf added",
                             "tree to the original"}};
#endif

inline float Mul(float a, float b, uint32_t fz) { return x86_ftzs(x86_mulss(a, b), fz); }
inline float Sub(float a, float b, uint32_t fz) { return x86_ftzs(x86_subss(a, b), fz); }
inline float Add(float a, float b, uint32_t fz) { return x86_ftzs(x86_addss(a, b), fz); }
inline x86_v4u Lane(float f) { return x86_v4u{x86_u(f), 0u, 0u, 0u}; }
inline x86_v4u LaneBits(uint32_t u) { return x86_v4u{u, 0u, 0u, 0u}; }
inline x86_v4u Splat(float f) { return x86_v4u{x86_u(f), x86_u(f), x86_u(f), x86_u(f)}; }
// [a, a + an) and [b, b + bn) share a byte
inline bool Overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
    return uint64_t(a) < uint64_t(b) + bn && uint64_t(b) < uint64_t(a) + an;
}

// ---- FBox::TransformBy

void BoxTransform(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, box = ctx.ecx, ret = X86_MEM32(e + 4), m = X86_MEM32(e + 8), E = e - 4;
    // the frames reach e - 0xA4: a box or matrix there would be read after a store
    if (ctx.df || Overlap(box, 0x1C, e - 0xA8, 0xA8) || Overlap(m, 0x40, e - 0xA8, 0xA8) ||
        Overlap(ret, 0x1C, e - 0xA8, 0xB0)) {
        HOT_PATH(g_paths, 1);
        __imp__sub_0009F94E(ctx, base);
        return;
    }
    const uint32_t fz = x86_fzmask(ctx.mxcsr);
    const x86_v4u x4 = X86_LD128(m), x5 = X86_LD128(m + 0x10), x6 = X86_LD128(m + 0x20), x7 = X86_LD128(m + 0x30);
    const uint32_t one = X86_MEM32(0x47ED48u);
    float lo[3], hi[3];
    x86_v4u x0, x1, x2, x3;
    float px = 0, py = 0, pz = 0;
    bool valid = false;
    for (uint32_t i = 0; i < 2; i++)
        for (uint32_t j = 0; j < 2; j++)
            for (uint32_t k = 0; k < 2; k++) {
                px = hot::F32(base, box + 12 * i);
                py = hot::F32(base, box + 4 + 12 * j);
                pz = hot::F32(base, box + 8 + 12 * k);
                // sub_000719CE: (v.x*r0 + v.y*r1) + (v.z*r2 + v.w*r3)
                x0 = x86_ftz(x86_mulps(Splat(px), x4), fz);
                x1 = x86_ftz(x86_mulps(Splat(py), x5), fz);
                x2 = x86_ftz(x86_mulps(Splat(pz), x6), fz);
                x0 = x86_ftz(x86_addps(x0, x1), fz);
                x3 = x86_ftz(x86_mulps(Splat(x86_f(one)), x7), fz);
                x2 = x86_ftz(x86_addps(x2, x3), fz);
                x0 = x86_ftz(x86_addps(x0, x2), fz);
                const float t[3] = {x86_f(x0[0]), x86_f(x0[1]), x86_f(x0[2])};
                if (valid) {  // the first corner replaces FBox(0)
                    for (int l = 0; l < 3; l++) lo[l] = sse_min(t[l], lo[l]);
                    for (int l = 0; l < 3; l++) hi[l] = sse_max(t[l], hi[l]);
                } else {
                    for (int l = 0; l < 3; l++) lo[l] = hi[l] = t[l];
                    valid = true;
                }
            }
    // the frame as the last corner leaves it
    X86_MEM32(E) = ctx.ebp;
    X86_MEM32(E - 0x04) = box + 0x1C;
    X86_MEM32(E - 0x08) = box + 0x18;
    X86_MEM32(E - 0x0C) = 0u;
    X86_MEM32(E - 0x10) = 0u;
    X86_MEM32(E - 0x14) = 0u;
    X86_MEM32(E - 0x18) = box + 4;
    X86_MEM32(E - 0x1C) = box + 8;
    X86_MEM32(E - 0x20) = E - 0x30;
    X86_MEM32(E - 0x24) = E - 0x6C;
    X86_MEM32(E - 0x30) = x0[0];
    X86_MEM32(E - 0x2C) = x0[1];
    X86_MEM32(E - 0x28) = x0[2];
    X86_MEMF32(E - 0x40) = px;
    X86_MEMF32(E - 0x3C) = py;
    X86_MEMF32(E - 0x38) = pz;
    X86_MEM32(E - 0x34) = one;
    X86_ST128(E - 0x50, x0);
    X86_MEM8(E - 0x54) = 1;
    for (int l = 0; l < 3; l++) {
        X86_MEMF32(E - 0x6C + 4 * l) = lo[l];
        X86_MEMF32(E - 0x60 + 4 * l) = hi[l];
    }
    X86_MEM32(E - 0x70) = ctx.ebx;
    X86_MEM32(E - 0x74) = ctx.esi;
    X86_MEM32(E - 0x78) = ctx.edi;
    // the last call to sub_000719CE (esi and edi as the copy of its result left them) and its frame
    X86_MEM32(E - 0x7C) = 7u;  // push 7, pop ecx for the rep movsd over the first argument's slot
    X86_MEM32(E - 0x80) = E - 0x50;
    X86_MEM32(E - 0x84) = 0x9F9E6u;
    X86_MEM32(E - 0x88) = E;
    X86_MEM32(E - 0x8C) = m;
    X86_ST128(E - 0x9C, x0);
    X86_MEM32(E - 0xA0) = E - 0x44;
    X86_MEM32(E - 0xA4) = E - 0x24;
    std::memmove(X86_PTR(uint8_t, ret), X86_PTR(uint8_t, E - 0x6C), 0x1C);
    ctx.xmm[0] = x86_xm(Lane(hi[0]));
    ctx.xmm[1] = x86_xm(Lane(hi[1]));
    ctx.xmm[2] = x86_xm(Lane(hi[2]));
    ctx.xmm[3] = x86_xm(x3);
    ctx.xmm[4] = x86_xm(x4);
    ctx.xmm[5] = x86_xm(x5);
    ctx.xmm[6] = x86_xm(x6);
    ctx.xmm[7] = x86_xm(x7);
    ctx.eax = ret;
    ctx.ecx = 0u;
    ctx.esp = e + 12;
    HOT_PATH(g_paths, 0);
}

// ---- the plane tree walk

// sub_0017CC68 on (a, b) with xmm2 coming in as x2: the three absolutes, the x87 sum and xmm0 to xmm2 as it leaves
// them; false when the sum is NaN (the real call then)
inline bool AbsDot(X86Context& ctx, uint8_t* base, uint32_t a, uint32_t b, uint32_t fz, float (&abs)[3], double& sum,
                   x86_v4u& x0, x86_v4u& x1, x86_v4u& x2) {
    x0 = x86_v4u{0u, 0u, 0u, 0u};
    for (uint32_t i = 0; i < 3; i++) {
        const float p = Mul(hot::F32(base, a + 4 * i), hot::F32(base, b + 4 * i), fz);
        x1 = Lane(p);
        if (p >= 0.0f) {
            abs[i] = p;
        } else if (i < 2) {
            x2 = x0;
            x2[0] = x86_u(Sub(x86_f(x0[0]), p, fz));
            abs[i] = x86_f(x2[0]);
        } else {
            x0[0] = x86_u(Sub(x86_f(x0[0]), p, fz));
            abs[i] = x86_f(x0[0]);
        }
    }
    sum = x87_prec(ctx, x87_prec(ctx, double(abs[2]) + double(abs[1])) + double(abs[0]));
    return !std::isnan(sum);
}

// a call the original makes, with the registers this walk keeps in locals put in the context and read back
struct Regs {
    uint32_t eax, ecx, ebx, esi, edi;
    x86_v4u x0, x1, x2;
};
inline void Call(X86Context& ctx, uint8_t* base, Regs& r, uint32_t esp, uint32_t ret, void (*fn)(X86Context&, uint8_t*)) {
    X86_MEM32(esp) = ret;
    ctx.eax = r.eax;
    ctx.ecx = r.ecx;
    ctx.ebx = r.ebx;
    ctx.esi = r.esi;
    ctx.edi = r.edi;
    ctx.esp = esp;
    ctx.xmm[0] = x86_xm(r.x0);
    ctx.xmm[1] = x86_xm(r.x1);
    ctx.xmm[2] = x86_xm(r.x2);
    fn(ctx, base);
    r.eax = ctx.eax;
    r.ecx = ctx.ecx;
    r.ebx = ctx.ebx;
    r.esi = ctx.esi;
    r.edi = ctx.edi;
    r.x0 = x86_vu(ctx.xmm[0]);
    r.x1 = x86_vu(ctx.xmm[1]);
    r.x2 = x86_vu(ctx.xmm[2]);
}

// one call: the return address at ctx.esp, the arguments above it; xmm0 to xmm2 in r, the rest in ctx
void Walk(X86Context& ctx, uint8_t* base, Regs& r) {
    const uint32_t e = ctx.esp, E = e - 4, fz = x86_fzmask(ctx.mxcsr);
    const uint32_t ebp_in = ctx.ebp, ebx_in = r.ebx, esi_in = r.esi, edi_in = r.edi;
    X86_MEM32(E) = ebp_in;
    X86_MEM32(E - 0x20) = ebx_in;
    X86_MEM32(E - 0x24) = esi_in;
    X86_MEM32(E - 0x28) = edi_in;
    ctx.ebp = E;
    uint32_t index = X86_MEM32(E + 0xC);
    for (;;) {
        HOT_PATH(g_paths, 2);
        const uint32_t nodes = X86_MEM32(X86_MEM32(E + 8) + 0x58), node = index * 0x70u + nodes;
        // the walk waits on each node's cache miss: the back and front nodes asked for while this one's plane is
        // worked out (a prefetch only, the guest sees nothing of it)
        for (uint32_t side = 0x28; side <= 0x2C; side += 4)
            if (const uint32_t child = X86_MEM32(node + side); child != 0xFFFFFFFFu) {
                __builtin_prefetch(X86_PTR(uint8_t, child * 0x70u + nodes));
                __builtin_prefetch(X86_PTR(uint8_t, child * 0x70u + nodes + 0x50));
            }
        r.ebx = node;
        X86_MEM32(E - 0x2C) = E + 0x1C;
        X86_MEM32(E - 0x30) = node;
        float abs[3];
        double sum;
        x86_v4u a0, a1, a2 = r.x2;
        if (AbsDot(ctx, base, node, E + 0x1C, fz, abs, sum, a0, a1, a2)) {
            X86_MEM32(E - 0x34) = 0x17CEC6u;
            X86_MEM32(E - 0x38) = E;
            X86_MEMF32(E - 0x3C) = abs[0];
            X86_MEMF32(E - 0x2C) = abs[1];
            X86_MEMF32(E - 0x30) = abs[2];
            x87_push(ctx, sum);
            r.x0 = a0;
            r.x1 = a1;
            r.x2 = a2;
            r.eax = node;
            r.ecx = E + 0x1C;
        } else {
            HOT_PATH(g_paths, 3);
            r.eax = E + 0x1C;
            Call(ctx, base, r, E - 0x34, 0x17CEC6u, sub_0017CC68);
        }
        // the plane's distance in SSE, the pushout stored from the x87
        r.x0 = LaneBits(X86_MEM32(node + 4));
        r.x0[0] = x86_u(Mul(x86_f(r.x0[0]), hot::F32(base, E + 0x14), fz));
        const float pushout = float(X87_ST(0));
        X86_MEMF32(E - 4) = pushout;
        x87_pop(ctx);
        r.x1 = LaneBits(X86_MEM32(node + 8));
        r.x1[0] = x86_u(Mul(x86_f(r.x1[0]), hot::F32(base, E + 0x18), fz));
        r.x0[0] = x86_u(Add(x86_f(r.x0[0]), x86_f(r.x1[0]), fz));
        r.x1 = LaneBits(X86_MEM32(node));
        r.x1[0] = x86_u(Mul(x86_f(r.x1[0]), hot::F32(base, E + 0x10), fz));
        r.x0[0] = x86_u(Add(x86_f(r.x0[0]), x86_f(r.x1[0]), fz));
        r.x0[0] = x86_u(Sub(x86_f(r.x0[0]), hot::F32(base, node + 0xC), fz));
        r.x1 = LaneBits(X86_MEM32(E - 4));
        const float fa = x86_f(r.x1[0]), dist = x86_f(r.x0[0]);
        r.ecx = X86_MEM32(E - 0x2C);  // pop ecx, pop ecx
        X86_MEM32(E + 0xC) = r.x0[0];
        if (fa > dist) {
            r.eax = X86_MEM32(node + 0x28);
            if (r.eax != 0xFFFFFFFFu) {
                // the back side: the arguments (tree, back, point, extent, out) pushed as the original's movsd do
                X86_MEM32(E - 0x2C) = X86_MEM32(E + 0x28);
                X86_MEM32(E - 0x38) = X86_MEM32(E + 0x1C);
                X86_MEM32(E - 0x34) = X86_MEM32(E + 0x20);
                X86_MEM32(E - 0x30) = X86_MEM32(E + 0x24);
                X86_MEM32(E - 0x44) = X86_MEM32(E + 0x10);
                X86_MEM32(E - 0x40) = X86_MEM32(E + 0x14);
                X86_MEM32(E - 0x48) = r.eax;
                X86_MEM32(E - 0x4C) = X86_MEM32(E + 8);
                X86_MEM32(E - 0x3C) = X86_MEM32(E + 0x18);
                r.esi = E + 0x1C;
                r.edi = E - 0x38;
                X86_MEM32(E - 0x50) = 0x17CF2Eu;
                ctx.esp = E - 0x50;
                Walk(ctx, base, r);
                ctx.ebp = E;
            } else {
                r.eax = node + 0x50;
                if (X86_MEM32(node + 0x50) == 0xFFFFFFFFu) goto front;
                HOT_PATH(g_paths, 4);
                r.ecx = X86_MEM32(E + 0x28);
                X86_MEM32(E - 0x2C) = r.eax;
                Call(ctx, base, r, E - 0x30, 0x17CF44u, sub_000A1C15);
                ctx.ebp = E;
            }
            r.x0 = LaneBits(X86_MEM32(E + 0xC));
        }
    front:
        r.x1 = Lane(Sub(0.0f, hot::F32(base, E - 4), fz));
        if (x86_f(r.x0[0]) > x86_f(r.x1[0])) {
            r.eax = X86_MEM32(node + 0x2C);
            if (r.eax != 0xFFFFFFFFu) {
                // the front side by the loop: point and extent copied through the locals and back
                for (uint32_t i = 0; i < 12; i += 4) {
                    X86_MEM32(E - 0x1C + i) = X86_MEM32(E + 0x1C + i);
                    X86_MEM32(E - 0x10 + i) = X86_MEM32(E + 0x10 + i);
                }
                r.esi = E - 0x10;
                r.edi = E + 0x28;
                index = r.eax;
                continue;
            }
            r.ebx = node + 0x54;
            if (X86_MEM32(node + 0x54) != 0xFFFFFFFFu) {
                HOT_PATH(g_paths, 4);
                r.ecx = X86_MEM32(E + 0x28);
                X86_MEM32(E - 0x2C) = r.ebx;
                Call(ctx, base, r, E - 0x30, 0x17CF9Au, sub_000A1C15);
                ctx.ebp = E;
            }
        }
        break;
    }
    r.ebx = ebx_in;
    r.esi = esi_in;
    r.edi = edi_in;
    ctx.ebp = ebp_in;
    ctx.esp = e + 4;
}

void Tree(X86Context& ctx, uint8_t* base) {
    if (ctx.df) {
        HOT_PATH(g_paths, 5);
        __imp__sub_0017CEA7(ctx, base);
        return;
    }
    Regs r{ctx.eax, ctx.ecx, ctx.ebx, ctx.esi, ctx.edi, x86_vu(ctx.xmm[0]), x86_vu(ctx.xmm[1]), x86_vu(ctx.xmm[2])};
    Walk(ctx, base, r);
    ctx.eax = r.eax;
    ctx.ecx = r.ecx;
    ctx.ebx = r.ebx;
    ctx.esi = r.esi;
    ctx.edi = r.edi;
    ctx.xmm[0] = x86_xm(r.x0);
    ctx.xmm[1] = x86_xm(r.x1);
    ctx.xmm[2] = x86_xm(r.x2);
}

#ifdef CT_VERIFY_HOT
// the out array (data, count, max): when the native walk made it reallocate, the reference run would grow it again
struct ArrayState {
    uint32_t arr, data, max;
};
bool SameArray(uint8_t* base, const void* p) {
    const ArrayState& s = *static_cast<const ArrayState*>(p);
    return X86_MEM32(s.arr) == s.data && X86_MEM32(s.arr + 8) == s.max;
}
thread_local int t_inside = 0;  // the reference run's own recursion runs the original alone
#endif

}  // namespace

#ifndef CT_VERIFY_HOT
X86_FUNC(sub_0009F94E) { BoxTransform(ctx, base); }
X86_FUNC(sub_0017CEA7) { Tree(ctx, base); }
#else
X86_FUNC(sub_0009F94E) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0xC0, 0xD0);
    ranges.Add(X86_MEM32(ctx.esp + 4), 0x1C);
    hot::VerifyAll("sub_0009F94E", ctx, base, BoxTransform, __imp__sub_0009F94E, ranges, calls, bad, &g_paths);
}
X86_FUNC(sub_0017CEA7) {
    if (t_inside) {
        __imp__sub_0017CEA7(ctx, base);
        return;
    }
    static std::atomic<uint64_t> calls{0}, bad{0}, skipped{0};
    const uint32_t arr = X86_MEM32(ctx.esp + 0x24);
    // room for 256 more items first (the game's FArray::Realloc, its frames below the compared stack), so that
    // neither run reallocates and both can be compared
    if (int32_t(X86_MEM32(arr + 8)) < int32_t(X86_MEM32(arr + 4)) + 256) {
        X86Context t = ctx;
        t.esp = ctx.esp - 0x1C00;
        X86_MEM32(t.esp) = 0u;
        X86_MEM32(t.esp + 4) = 4u;
        t.ecx = arr;
        X86_MEM32(arr + 8) = X86_MEM32(arr + 4) + 256;
        sub_0001184E(t, base);
    }
    const ArrayState s{arr, X86_MEM32(arr), X86_MEM32(arr + 8)};
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0x1800, 0x1828);
    ranges.Add(arr, 12);
    const uint32_t slots = s.max < 0x1000u ? s.max * 4 : 0x4000u;
    if (s.data && slots) ranges.Add(s.data, slots);
    t_inside++;
    hot::VerifyAll("sub_0017CEA7", ctx, base, Tree, __imp__sub_0017CEA7, ranges, calls, bad, &g_paths, SameArray, &s,
                   &skipped);
    t_inside--;
}
#endif
#endif  // CT_IMAGE_SC3
