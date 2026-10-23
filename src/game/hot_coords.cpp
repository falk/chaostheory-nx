// Native forms of sc3.xbe's FVector-by-FCoords transforms (Unreal's TransformVectorBy and TransformPointBy), x87
// leaves the actor, bone and collision code runs for every vector it moves between frames. An FCoords is four
// vectors: Origin (+0), XAxis (+0xC), YAxis (+0x18), ZAxis (+0x24); out.x = (v.x * X.x + v.y * X.y) + v.z * X.z,
// likewise y and z, each product and sum rounded by the x87 precision control. Each rewrite leaves the guest as the
// original does: the stores, registers, the x87 slots below the top (the popped products) and the stack bytes. A
// result that is NaN goes to the original, whose NaN the generated code makes (CT_VERIFY_HOT compares every call).
//   sub_00040E59  cdecl (coords, v, out): out = v rotated into coords (the leaf)
//   sub_00040DE5  cdecl (coords, v, out): out = (v - Origin) rotated (the leaf; its tail is split off as
//                 sub_00040E2F)
//   sub_00040EEA  thiscall v, (ret, coords), ret 8: FVector::TransformVectorBy through a frame temporary; eax = ret
//   sub_00040EC1  thiscall v, (ret, coords), ret 8: FVector::TransformPointBy, the same around sub_00040DE5
//   sub_00040F13  thiscall c, (coords), ret 4: FCoords::operator*=: the origin by TransformPointBy, then the three
//                 axes by TransformVectorBy, each copied back; eax = this
#ifdef CT_IMAGE_SC3
#include <cmath>
#include <initializer_list>

#include "game/hot_paths.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_00040E59);
X86_EXTERN_FUNC(__imp__sub_00040DE5);
X86_EXTERN_FUNC(__imp__sub_00040EEA);
X86_EXTERN_FUNC(__imp__sub_00040EC1);
X86_EXTERN_FUNC(__imp__sub_00040F13);

namespace {

#ifdef CT_VERIFY_HOT
hot::PathCounts g_paths{{}, {"leaf", "point leaf", "vector", "point", "coords", "to the original"}};
#endif

// a rotated vector and the products the x87 leaves in its popped slots
struct Rot {
    double x, y, z, cx2, cy2, cz2, bx1;
};

struct Prec {
    bool full;  // precision control 53 or 64 bits: no rounding to float
    double operator()(double v) const { return full ? v : double(float(v)); }
};

// a, b, c by the axes of the coords at m, in the original's order; false when a result is NaN
inline bool Rotate(uint8_t* base, Prec p, double a, double b, double c, uint32_t m, Rot& r) {
    auto f = [&](uint32_t o) { return double(X86_MEMF32(m + o)); };
    const double ax0 = p(a * f(0x0C)), ay0 = p(a * f(0x18)), az0 = p(a * f(0x24));
    const double bx1 = p(b * f(0x10)), by1 = p(b * f(0x1C)), bz1 = p(b * f(0x28));
    const double x = p(ax0 + bx1), z = p(az0 + bz1), y = p(ay0 + by1);
    r.cx2 = p(c * f(0x14));
    r.cy2 = p(c * f(0x20));
    r.cz2 = p(c * f(0x2C));
    r.bx1 = bx1;
    r.x = p(x + r.cx2);
    r.z = p(z + r.cz2);
    r.y = p(y + r.cy2);
    return !(std::isnan(r.x) || std::isnan(r.y) || std::isnan(r.z));
}

// v (minus the origin when point) rotated by m
inline bool Transform(uint8_t* base, Prec p, uint32_t v, uint32_t m, bool point, Rot& r) {
    double a = X86_MEMF32(v), b = X86_MEMF32(v + 4), c = X86_MEMF32(v + 8);
    if (point) {
        a = p(a - double(X86_MEMF32(m)));
        b = p(b - double(X86_MEMF32(m + 4)));
        c = p(c - double(X86_MEMF32(m + 8)));
    }
    return Rotate(base, p, a, b, c, m, r);
}

// the x87 slots the leaf leaves below the top, and its three stores
inline void Finish(X86Context& ctx, uint8_t* base, const Rot& r, uint32_t out) {
    const uint32_t t = ctx.top;
    ctx.st[(t - 1) & 7] = r.z;
    ctx.st[(t - 2) & 7] = r.y;
    ctx.st[(t - 3) & 7] = r.x;
    ctx.st[(t - 4) & 7] = r.cy2;
    ctx.st[(t - 5) & 7] = r.cz2;
    ctx.st[(t - 6) & 7] = r.cx2;
    ctx.st[(t - 7) & 7] = r.bx1;
    X86_MEMF32(out) = float(r.x);
    X86_MEMF32(out + 4) = float(r.y);
    X86_MEMF32(out + 8) = float(r.z);
}

inline Prec PrecOf(const X86Context& ctx) { return {(ctx.fcw & 0x300) != 0}; }

// the leaves: push esi, push edi; edx = coords
template <bool kPoint>
void Leaf(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, m = X86_MEM32(e + 4), v = X86_MEM32(e + 8), out = X86_MEM32(e + 12);
    Rot r;
    if (!Transform(base, PrecOf(ctx), v, m, kPoint, r)) {
        HOT_PATH(g_paths, 5);
        (kPoint ? __imp__sub_00040DE5 : __imp__sub_00040E59)(ctx, base);
        return;
    }
    X86_MEM32(e - 4) = ctx.esi;
    X86_MEM32(e - 8) = ctx.edi;
    Finish(ctx, base, r, out);
    ctx.edx = m;
    ctx.esp = e + 4;
}

// the frame of sub_00040EEA or sub_00040EC1 entered at e (ecx v, the leaf's result in its temporary at e - 16), the
// leaf's own below it; esi and edi as they are at the call
inline void WrapperFrame(X86Context& ctx, uint8_t* base, uint32_t e, uint32_t m, uint32_t esi, uint32_t edi,
                         uint32_t leaf_ret, const Rot& r) {
    X86_MEM32(e - 4) = ctx.ebp;
    X86_MEM32(e - 20) = esi;
    X86_MEM32(e - 24) = edi;
    X86_MEM32(e - 28) = e - 16;
    X86_MEM32(e - 32) = ctx.ecx;
    X86_MEM32(e - 36) = m;
    X86_MEM32(e - 40) = leaf_ret;
    X86_MEM32(e - 44) = esi;
    X86_MEM32(e - 48) = edi;
    Finish(ctx, base, r, e - 16);
}

template <bool kPoint>
void Wrapper(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, ret = X86_MEM32(e + 4), m = X86_MEM32(e + 8);
    Rot r;
    if (!Transform(base, PrecOf(ctx), ctx.ecx, m, kPoint, r)) {
        HOT_PATH(g_paths, 5);
        (kPoint ? __imp__sub_00040EC1 : __imp__sub_00040EEA)(ctx, base);
        return;
    }
    WrapperFrame(ctx, base, e, m, ctx.esi, ctx.edi, kPoint ? 0x40ED6u : 0x40EFFu, r);
    std::memcpy(X86_PTR(uint8_t, ret), X86_PTR(uint8_t, e - 16), 12);
    ctx.eax = ret;
    ctx.edx = m;
    ctx.esp = e + 12;
}

inline bool Overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
    return uint64_t(a) < uint64_t(b) + bn && uint64_t(b) < uint64_t(a) + an;
}

// this's origin and axes by coords, through four calls whose frames lie at the same depth (the last one's stays)
void CoordsMul(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, c = ctx.ecx, m = X86_MEM32(e + 4);
    const Prec p = PrecOf(ctx);
    Rot r[4];
    // coords inside this would read rows already written: the original then
    if (Overlap(c, 0x30, m, 0x30) || !Transform(base, p, c, m, true, r[0]) ||
        !Transform(base, p, c + 0x0C, m, false, r[1]) || !Transform(base, p, c + 0x18, m, false, r[2]) ||
        !Transform(base, p, c + 0x24, m, false, r[3])) {
        HOT_PATH(g_paths, 5);
        __imp__sub_00040F13(ctx, base);
        return;
    }
    for (int i = 0; i < 4; i++) {
        X86_MEMF32(c + 12 * i) = float(r[i].x);
        X86_MEMF32(c + 12 * i + 4) = float(r[i].y);
        X86_MEMF32(c + 12 * i + 8) = float(r[i].z);
    }
    X86_MEM32(e - 4) = ctx.ebp;
    X86_MEM32(e - 20) = ctx.ebx;
    X86_MEM32(e - 24) = ctx.esi;
    X86_MEM32(e - 28) = ctx.edi;
    X86_MEM32(e - 32) = m;
    X86_MEM32(e - 36) = e - 16;
    X86_MEM32(e - 40) = 0x40F6Eu;
    const uint32_t ebp = ctx.ebp;
    ctx.ebp = e - 4;
    ctx.ecx = c + 0x24;
    WrapperFrame(ctx, base, e - 40, m, e - 4, c + 0x24, 0x40EFFu, r[3]);  // the last call: this's z axis
    std::memcpy(X86_PTR(uint8_t, e - 16), X86_PTR(uint8_t, e - 56), 12);
    ctx.ebp = ebp;
    ctx.eax = c;
    ctx.edx = m;
    ctx.esp = e + 8;
}

#ifdef CT_VERIFY_HOT
void Verify(const char* name, X86Context& ctx, uint8_t* base, void (*native)(X86Context&, uint8_t*),
            void (*original)(X86Context&, uint8_t*), uint32_t below, std::initializer_list<hot::Region> extra,
            std::atomic<uint64_t>& calls, std::atomic<uint64_t>& bad) {
    hot::Ranges ranges;
    ranges.Add(ctx.esp - below, below + 0x10);
    for (const hot::Region& x : extra) ranges.Add(x.va, x.size);
    hot::VerifyAll(name, ctx, base, native, original, ranges, calls, bad, &g_paths);
}
#endif

}  // namespace

#ifndef CT_VERIFY_HOT
X86_FUNC(sub_00040E59) { Leaf<false>(ctx, base); }
X86_FUNC(sub_00040DE5) { Leaf<true>(ctx, base); }
X86_FUNC(sub_00040EEA) { Wrapper<false>(ctx, base); }
X86_FUNC(sub_00040EC1) { Wrapper<true>(ctx, base); }
X86_FUNC(sub_00040F13) { CoordsMul(ctx, base); }
#else
#define HOT_COORDS_VERIFY(fn, native, path, below, ...)                                       \
    X86_FUNC(fn) {                                                                            \
        static std::atomic<uint64_t> calls{0}, bad{0};                                        \
        HOT_PATH(g_paths, path);                                                              \
        Verify(#fn, ctx, base, native, __imp__##fn, below, {__VA_ARGS__}, calls, bad);        \
    }
HOT_COORDS_VERIFY(sub_00040E59, Leaf<false>, 0, 0x40, {X86_MEM32(ctx.esp + 8), 12}, {X86_MEM32(ctx.esp + 12), 12})
HOT_COORDS_VERIFY(sub_00040DE5, Leaf<true>, 1, 0x40, {X86_MEM32(ctx.esp + 8), 12}, {X86_MEM32(ctx.esp + 12), 12})
HOT_COORDS_VERIFY(sub_00040EEA, Wrapper<false>, 2, 0x60, {ctx.ecx, 12}, {X86_MEM32(ctx.esp + 4), 12})
HOT_COORDS_VERIFY(sub_00040EC1, Wrapper<true>, 3, 0x60, {ctx.ecx, 12}, {X86_MEM32(ctx.esp + 4), 12})
HOT_COORDS_VERIFY(sub_00040F13, CoordsMul, 4, 0x80, {ctx.ecx, 0x30})
#endif
#endif  // CT_IMAGE_SC3
