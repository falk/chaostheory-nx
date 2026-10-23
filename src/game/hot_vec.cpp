// Native forms of sc3.xbe's small FVector leaves, SSE scalar arithmetic with an x87 result. The SSE steps use the
// generated code's own helpers (x86_mulss, x86_subss, x86_addss in operand order, the MXCSR flush mask), so every
// lane is the original's; an x87 result that is NaN goes to the original before anything is written. The xmm
// registers, the x87 slots, the frames (including the callee's that sub_0004E378 inlines) and eax/ecx are left as
// the original leaves them (CT_VERIFY_HOT compares every call).
//   sub_0017CC68  cdecl (a, b): |a.x*b.x| + |a.y*b.y| + |a.z*b.z| on the x87 (z + y first); the three absolutes
//                 stored over the frame's ecx slot and the two argument slots
//   sub_00040357  cdecl (float s): appSqrt, s * rsqrt(s) with one Newton step, 0 for 0, pushed on the x87
//   sub_0004E378  thiscall v, (ret), ret 4: FVector::SafeNormal: the zero vector (0x5CD620) when the size squared
//                 is below the double at 0x48D710, else v * (1 / appSqrt(size squared))
//   sub_000719CE  thiscall m, (ret, v), ret 8: FMatrix * FPlane, (v.x*r0 + v.y*r1) + (v.z*r2 + v.w*r3) in SSE
//                 through a frame temporary
//   sub_00071AC9  thiscall m: FMatrix::Determinant on the x87 (cofactors of the lower rows, one kept as a float in
//                 the frame); it pushes nine values, so all eight slots wrap and are left as the generated code
//                 leaves them
#ifdef CT_IMAGE_SC3
#include <cmath>

#include "game/hot_paths.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_0017CC68);
X86_EXTERN_FUNC(__imp__sub_00040357);
X86_EXTERN_FUNC(__imp__sub_0004E378);
X86_EXTERN_FUNC(__imp__sub_000719CE);
X86_EXTERN_FUNC(__imp__sub_00071AC9);

namespace {

#ifdef CT_VERIFY_HOT
hot::PathCounts g_paths{{}, {"abs dot", "sqrt", "normal", "normal of a small vector", "to the original", "matrix by plane", "determinant"}};
#endif

inline float Mul(float a, float b, uint32_t fz) { return x86_ftzs(x86_mulss(a, b), fz); }
inline float Sub(float a, float b, uint32_t fz) { return x86_ftzs(x86_subss(a, b), fz); }
inline float Add(float a, float b, uint32_t fz) { return x86_ftzs(x86_addss(a, b), fz); }
inline x86_v4u Lane(float f) { return x86_v4u{x86_u(f), 0u, 0u, 0u}; }
// the generated code's std::sqrt (clang, no errno): one fsqrt, the default NaN below zero
inline float Fsqrt(float s) {
#if defined(__aarch64__)
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(s));
    return r;
#else
    return std::sqrt(s);
#endif
}

void AbsDot(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, a = X86_MEM32(e + 4), b = X86_MEM32(e + 8), fz = x86_fzmask(ctx.mxcsr);
    x86_v4u x0 = {0u, 0u, 0u, 0u}, x1, x2 = x86_vu(ctx.xmm[2]);
    float abs[3];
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
    const double sum = x87_prec(ctx, x87_prec(ctx, double(abs[2]) + double(abs[1])) + double(abs[0]));
    if (std::isnan(sum)) {
        HOT_PATH(g_paths, 4);
        __imp__sub_0017CC68(ctx, base);
        return;
    }
    X86_MEM32(e - 4) = ctx.ebp;
    X86_MEMF32(e - 8) = abs[0];
    X86_MEMF32(e + 8) = abs[1];
    X86_MEMF32(e + 4) = abs[2];
    x87_push(ctx, sum);
    ctx.xmm[0] = x86_xm(x0);
    ctx.xmm[1] = x86_xm(x1);
    ctx.xmm[2] = x86_xm(x2);
    ctx.eax = a;
    ctx.ecx = b;
    ctx.esp = e + 4;
}

// sub_00040357's arithmetic on s: the result, and xmm0 to xmm4 as it leaves them (xmm2's upper lanes kept)
struct SqrtRegs {
    x86_v4u x0, x1, x2, x3, x4;
};
inline float SqrtOf(uint8_t* base, float s, uint32_t fz, SqrtRegs& r) {
    const float c1 = hot::F32(base, 0x482258u), c2 = hot::F32(base, 0x47EE08u);
    r.x1 = Lane(s);
    r.x0 = Lane(1.0f / Fsqrt(s));  // rsqrtss as the generated code takes it
    r.x3 = Lane(c1);
    r.x2[0] = r.x0[0];
    r.x0[0] = x86_u(Mul(x86_f(r.x0[0]), s, fz));
    r.x0[0] = x86_u(Mul(x86_f(r.x0[0]), x86_f(r.x2[0]), fz));
    r.x2[0] = x86_u(Mul(x86_f(r.x2[0]), c2, fz));
    r.x3[0] = x86_u(Sub(x86_f(r.x3[0]), x86_f(r.x0[0]), fz));
    r.x3[0] = x86_u(Mul(x86_f(r.x3[0]), x86_f(r.x2[0]), fz));
    r.x4 = x86_v4u{sse_cmp(0.0f, s, 4), 0u, 0u, 0u};
    r.x3[0] = x86_u(Mul(x86_f(r.x3[0]), s, fz));
    r.x3 &= r.x4;
    return x86_f(r.x3[0]);
}
// its frame below the return address at e (ebp the caller's)
inline void SqrtFrame(uint8_t* base, uint32_t e, uint32_t ebp, float q) {
    X86_MEM32(e - 4) = ebp;
    X86_MEM32(e - 8) = 0u;
    X86_MEM32(e - 12) = X86_MEM32(0x47EE08u);
    X86_MEM32(e - 16) = X86_MEM32(0x482258u);
    X86_MEMF32(e - 20) = q;
}
inline void PutRegs(X86Context& ctx, const SqrtRegs& r) {
    ctx.xmm[0] = x86_xm(r.x0);
    ctx.xmm[1] = x86_xm(r.x1);
    ctx.xmm[2] = x86_xm(r.x2);
    ctx.xmm[3] = x86_xm(r.x3);
    ctx.xmm[4] = x86_xm(r.x4);
}

void Sqrt(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp;
    SqrtRegs r;
    r.x2 = x86_vu(ctx.xmm[2]);
    const float q = SqrtOf(base, hot::F32(base, e + 4), x86_fzmask(ctx.mxcsr), r);
    SqrtFrame(base, e, ctx.ebp, q);
    PutRegs(ctx, r);
    x87_push(ctx, double(q));
    ctx.esp = e + 4;
}

void SafeNormal(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, v = ctx.ecx, ret = X86_MEM32(e + 4), fz = x86_fzmask(ctx.mxcsr);
    if (ctx.df) {
        HOT_PATH(g_paths, 4);
        __imp__sub_0004E378(ctx, base);
        return;
    }
    const float x = hot::F32(base, v), y = hot::F32(base, v + 4), z = hot::F32(base, v + 8);
    const float xx = Mul(x, x, fz), yy = Mul(y, y, fz), zz = Mul(z, z, fz);
    const float s = Add(Add(xx, yy, fz), zz, fz);
    const double t = X86_MEMF64(0x48D710u);
    const uint32_t top = ctx.top;
    if (!(std::isnan(t) || std::isnan(double(s))) && !(t < double(s)) && !(t == double(s))) {
        HOT_PATH(g_paths, 3);
        X86_MEM32(e - 4) = ctx.ebp;
        X86_MEMF32(e - 8) = s;
        X86_MEM32(e - 12) = ctx.esi;
        X86_MEM32(e - 16) = ctx.edi;
        std::memcpy(X86_PTR(uint8_t, ret), X86_PTR(uint8_t, 0x5CD620u), 12);
        ctx.st[(top - 1) & 7] = double(s);
        ctx.st[(top - 2) & 7] = t;
        ctx.xmm[0] = x86_xm(Lane(z));
        ctx.xmm[1] = x86_xm(Lane(zz));
        ctx.xmm[2] = x86_xm(Lane(yy));
        ctx.xmm[3] = x86_xm(Lane(s));
        ctx.eax = ret;
        ctx.esp = e + 8;
        return;
    }
    SqrtRegs r;
    r.x2 = Lane(yy);
    const float q = SqrtOf(base, s, fz, r);
    const double k = x87_prec(ctx, double(hot::F32(base, 0x47ED48u)) / double(q));
    const float scale = float(k);
    const double px = x87_prec(ctx, double(scale) * double(x));
    if (std::isnan(k) || std::isnan(px)) {
        HOT_PATH(g_paths, 4);
        __imp__sub_0004E378(ctx, base);
        return;
    }
    const float pz = Mul(scale, z, fz), py = Mul(scale, y, fz);
    X86_MEM32(e - 4) = ctx.ebp;
    X86_MEMF32(e - 8) = scale;
    X86_MEM32(e - 12) = ctx.esi;
    X86_MEMF32(e - 16) = s;
    X86_MEM32(e - 20) = 0x4E3DBu;
    SqrtFrame(base, e - 20, e - 4, q);
    X86_MEMF32(ret) = float(px);
    X86_MEMF32(ret + 4) = py;
    X86_MEMF32(ret + 8) = pz;
    ctx.st[(top - 1) & 7] = px;
    ctx.st[(top - 2) & 7] = t;
    r.x0 = Lane(pz);
    r.x1 = Lane(py);
    PutRegs(ctx, r);
    ctx.eax = ret;
    ctx.ecx = x86_u(s);
    ctx.esp = e + 8;
}

inline x86_v4u Splat(float f) { return x86_v4u{x86_u(f), x86_u(f), x86_u(f), x86_u(f)}; }

void MatrixPlane(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, m = ctx.ecx, ret = X86_MEM32(e + 4), v = X86_MEM32(e + 8);
    if (ctx.df) {
        HOT_PATH(g_paths, 4);
        __imp__sub_000719CE(ctx, base);
        return;
    }
    const uint32_t fz = x86_fzmask(ctx.mxcsr);
    const x86_v4u x4 = X86_LD128(m), x5 = X86_LD128(m + 0x10), x6 = X86_LD128(m + 0x20), x7 = X86_LD128(m + 0x30);
    x86_v4u x0 = x86_ftz(x86_mulps(Splat(hot::F32(base, v)), x4), fz);
    const x86_v4u x1 = x86_ftz(x86_mulps(Splat(hot::F32(base, v + 4)), x5), fz);
    x86_v4u x2 = x86_ftz(x86_mulps(Splat(hot::F32(base, v + 8)), x6), fz);
    x0 = x86_ftz(x86_addps(x0, x1), fz);
    const x86_v4u x3 = x86_ftz(x86_mulps(Splat(hot::F32(base, v + 12)), x7), fz);
    x2 = x86_ftz(x86_addps(x2, x3), fz);
    x0 = x86_ftz(x86_addps(x0, x2), fz);
    X86_MEM32(e - 4) = ctx.ebp;
    X86_MEM32(e - 8) = m;
    X86_ST128(e - 24, x0);
    X86_MEM32(e - 28) = ctx.esi;
    X86_MEM32(e - 32) = ctx.edi;
    X86_ST128(ret, x0);
    ctx.xmm[0] = x86_xm(x86_v4u{x0[3], 0u, 0u, 0u});
    ctx.xmm[1] = x86_xm(x1);
    ctx.xmm[2] = x86_xm(x2);
    ctx.xmm[3] = x86_xm(x3);
    ctx.xmm[4] = x86_xm(x4);
    ctx.xmm[5] = x86_xm(x5);
    ctx.xmm[6] = x86_xm(x6);
    ctx.xmm[7] = x86_xm(x7);
    ctx.eax = ret;
    ctx.esp = e + 12;
}

// the original's instruction order, each result rounded by the precision control
void Determinant(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, m = ctx.ecx;
    const bool full = (ctx.fcw & 0x300) != 0;
    auto p = [full](double v) { return full ? v : double(float(v)); };
    auto f = [&](uint32_t o) { return double(hot::F32(base, m + o)); };
    const double v1 = f(0x28);
    const double v2 = p(v1 * f(0x3C));
    const double v3 = f(0x38);
    const double v4 = p(v3 * f(0x2C));
    const double v5 = p(v2 - v4);
    const double v6 = f(0x3C);
    const double v7 = p(v6 * f(0x18));
    const double v8 = f(0x38);
    const double v9 = p(v8 * f(0x1C));
    const double v10 = p(v7 - v9);
    const double v11 = f(0x2C);
    const double v12 = p(v11 * f(0x18));
    const double v13 = f(0x28);
    const double v14 = p(v13 * f(0x1C));
    const double v15 = p(v12 - v14);
    const double v16 = f(0x3C);
    const double v17 = p(v16 * f(0x8));
    const double v18 = f(0x38);
    const double v19 = p(v18 * f(0xC));
    const double v20 = p(v17 - v19);
    const double v21 = f(0x2C);
    const double v22 = p(v21 * f(0x8));
    const double v23 = f(0x28);
    const double v24 = p(v23 * f(0xC));
    const double v25 = p(v22 - v24);
    const double v26 = f(0x1C);
    const double v27 = p(v26 * f(0x8));
    const double v28 = f(0x18);
    const double v29 = p(v28 * f(0xC));
    const double v30 = p(v27 - v29);
    const float c = float(v30);  // fstp [ebp-4]
    const double v31 = p(v5 * f(0x14));
    const double v32 = p(v10 * f(0x24));
    const double v33 = p(v31 - v32);
    const double v34 = p(v15 * f(0x34));
    const double v35 = p(v33 + v34);
    const double v36 = p(v35 * f(0x0));
    const double v37 = p(v5 * f(0x4));
    const double v38 = p(v20 * f(0x24));
    const double v39 = p(v37 - v38);
    const double v40 = p(v25 * f(0x34));
    const double v41 = p(v39 + v40);
    const double v42 = p(v41 * f(0x10));
    const double v43 = p(v36 - v42);
    const double v44 = p(v10 * f(0x4));
    const double v45 = p(v20 * f(0x14));
    const double v46 = p(v44 - v45);
    const double v47 = double(c);
    const double v48 = p(v47 * f(0x34));
    const double v49 = p(v46 + v48);
    const double v50 = p(v49 * f(0x20));
    const double v51 = p(v43 + v50);
    const double v52 = p(v15 * f(0x4));
    const double v53 = p(v25 * f(0x14));
    const double v54 = p(v52 - v53);
    const double v55 = double(c);
    const double v56 = p(v55 * f(0x24));
    const double v57 = p(v54 + v56);
    const double v58 = p(v57 * f(0x30));
    const double v59 = p(v51 - v58);
    if (std::isnan(v59)) {  // every value flows into the result
        HOT_PATH(g_paths, 4);
        __imp__sub_00071AC9(ctx, base);
        return;
    }
    X86_MEM32(e - 4) = ctx.ebp;
    X86_MEMF32(e - 8) = c;
    const uint32_t t = ctx.top;
    ctx.st[t] = v56;
    ctx.st[(t + 1) & 7] = v58;
    ctx.st[(t + 2) & 7] = v59;
    ctx.st[(t + 3) & 7] = v25;
    ctx.st[(t + 4) & 7] = v20;
    ctx.st[(t + 5) & 7] = v15;
    ctx.st[(t + 6) & 7] = v10;
    ctx.st[(t + 7) & 7] = v59;
    ctx.top = (t - 1) & 7;
    ctx.esp = e + 4;
}

#ifdef CT_VERIFY_HOT
void Verify(const char* name, X86Context& ctx, uint8_t* base, void (*native)(X86Context&, uint8_t*),
            void (*original)(X86Context&, uint8_t*), uint32_t out, std::atomic<uint64_t>& calls,
            std::atomic<uint64_t>& bad) {
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0x40, 0x50);
    if (out) ranges.Add(out, 16);
    hot::VerifyAll(name, ctx, base, native, original, ranges, calls, bad, &g_paths);
}
#endif

}  // namespace

#ifndef CT_VERIFY_HOT
X86_FUNC(sub_0017CC68) { AbsDot(ctx, base); }
X86_FUNC(sub_00040357) { Sqrt(ctx, base); }
X86_FUNC(sub_0004E378) { SafeNormal(ctx, base); }
X86_FUNC(sub_000719CE) { MatrixPlane(ctx, base); }
X86_FUNC(sub_00071AC9) { Determinant(ctx, base); }
#else
X86_FUNC(sub_0017CC68) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    HOT_PATH(g_paths, 0);
    Verify("sub_0017CC68", ctx, base, AbsDot, __imp__sub_0017CC68, 0, calls, bad);
}
X86_FUNC(sub_00040357) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    HOT_PATH(g_paths, 1);
    Verify("sub_00040357", ctx, base, Sqrt, __imp__sub_00040357, 0, calls, bad);
}
X86_FUNC(sub_0004E378) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    HOT_PATH(g_paths, 2);
    uint32_t out;
    std::memcpy(&out, base + ctx.esp + 4, 4);
    Verify("sub_0004E378", ctx, base, SafeNormal, __imp__sub_0004E378, out, calls, bad);
}
X86_FUNC(sub_000719CE) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    HOT_PATH(g_paths, 5);
    uint32_t out;
    std::memcpy(&out, base + ctx.esp + 4, 4);
    Verify("sub_000719CE", ctx, base, MatrixPlane, __imp__sub_000719CE, out, calls, bad);
}
X86_FUNC(sub_00071AC9) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    HOT_PATH(g_paths, 6);
    Verify("sub_00071AC9", ctx, base, Determinant, __imp__sub_00071AC9, 0, calls, bad);
}
#endif
#endif  // CT_IMAGE_SC3
