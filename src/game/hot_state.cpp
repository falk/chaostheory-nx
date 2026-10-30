// Native form of sc3.xbe's render state flush, the game's D3D state cache that every draw runs before it calls the
// library (about 24 call sites). It is guest-memory work: three dirty lists of (value, next) nodes in the device
// wrapper (render states at this+0x4C74, texture stage states at +0x4C78 and +0x4C7C), each node compared with its
// cache slot, the library's deferred state tables (0x4346D0, 0x4344D0) and dirty mask (0x4344C8) written directly,
// and every other state handed to the same library function the original calls (SetRenderState_Simple,
// SetRenderState_*, SetTextureState_*, SetStreamSource, SetIndices, SetVertexShader), called as the original calls
// them: the same registers, arguments and return addresses on the guest stack. The registers, stores and stack bytes
// are the original's (CT_VERIFY_HOT compares every call; the library calls run twice there and set the same state,
// and the stack is compared down to the lowest argument this function pushes: below lie the return address slots
// and the callees' own frames, which a SetStreamSource whose AddRef and Release run through the guest overwrites on
// the first run only; a run where no buffer changes compares them too).
//   sub_00264604  thiscall this: the lists emptied (each head back to the sentinel 0x627A24), then the vertex
//                 streams (+0x5B50: wanted, +0x5B70: set, count +0x5BD8, previous count +0x5BDC), the index buffer
//                 (+0x5B90/+0x5B94, base vertex +0x5BE0/+0x5BE4) and the vertex shader (+0x5BE8/+0x5BEC)
#ifdef CT_IMAGE_SC3
#include "game/hot_paths.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_00264604);
#define HOT_STATE_CALLEES(X)                                                                                  \
    X(00428280) X(00428250) X(00428AA0) X(00428600) X(00428970) X(004289C0) X(00428A20) X(00428700)          \
    X(004294D0) X(00429560) X(00429600) X(00428650) X(004286C0) X(00428740) X(00428890) X(00428910)          \
    X(00428580) X(00429840) X(004298C0) X(004297E0) X(00429810) X(004285C0) X(004287A0) X(00429910)          \
    X(00428810) X(00429670) X(004296A0) X(00429710) X(00429780) X(004297A0) X(004297C0) X(00428AF0)          \
    X(00428C70) X(00428CB0) X(00428C00) X(00427CE0) X(00424630) X(004280E0)
#define HOT_STATE_EXTERN(a) X86_EXTERN_FUNC(sub_##a);
HOT_STATE_CALLEES(HOT_STATE_EXTERN)
#undef HOT_STATE_EXTERN

namespace {

using Fn = void (*)(X86Context&, uint8_t*);

#ifdef CT_VERIFY_HOT
hot::PathCounts g_paths{{}, {"flush", "render state", "render state call", "stage state", "stage state call",
                             "stream", "indices", "shader", "to the original"}};
#endif

// the render states from 0x88 on that have a setter of their own, with the return address of each call
struct Setter {
    Fn fn;
    uint32_t ret;
};
const Setter kRsSetters[0xA6 - 0x88] = {
    {sub_00428250, 0x264693u}, {sub_00428AA0, 0x2646A5u}, {sub_00428600, 0x2646B7u}, {sub_00428970, 0x2646C9u},
    {sub_004289C0, 0x2646DBu}, {sub_00428A20, 0x2646EDu}, {sub_00428700, 0x2646FFu}, {sub_004294D0, 0x264711u},
    {sub_00429560, 0x264723u}, {sub_00429600, 0x264735u}, {sub_004286C0, 0x264759u}, {sub_00428650, 0x264747u},
    {sub_00428740, 0x26476Bu}, {sub_00428890, 0x26477Du}, {sub_00428910, 0x26478Fu}, {sub_00428580, 0x2647A1u},
    {sub_00429840, 0x2647B3u}, {sub_004298C0, 0x2647C5u}, {sub_004297E0, 0x2647D7u}, {sub_00429810, 0x2647E9u},
    {sub_004285C0, 0x2647FBu}, {sub_004287A0, 0x26480Du}, {sub_00429910, 0x26481Cu}, {sub_00428810, 0x26482Bu},
    {sub_00429670, 0x26483Au}, {sub_004296A0, 0x264849u}, {sub_00429710, 0x264858u}, {sub_00429780, 0x264867u},
    {sub_004297A0, 0x264876u}, {sub_004297C0, 0x264885u},
};
// the two texture stage state lists: node base, stages of n states, cache, index table and the calls' returns
struct StageList {
    uint32_t head, nodes, per, shift, cache, table, ret[4];  // ret: 0x1C, 0x1D, 0x1E, 0x16..0x1B
};
const StageList kStageLists[2] = {
    {0x4C78u, 0x4D60u, 16, 7, 0x56D0u, 0x6274C0u, {0x26494Cu, 0x26495Au, 0x264968u, 0x264977u}},
    {0x4C7Cu, 0x5560u, 8, 6, 0x5AD0u, 0x6274E8u, {0x264A35u, 0x264A43u, 0x264A51u, 0x264A60u}},
};
constexpr uint32_t kSentinel = 0x627A24u, kDirty = 0x4344C8u, kStageState = 0x4344D0u, kRenderState = 0x4346D0u;

struct Regs {
    uint32_t eax, ecx, edx, ebx, esi, edi;
};
// a call the original makes: the return address below the pushed arguments at esp, the registers it sees
inline void Call(X86Context& ctx, uint8_t* base, Regs& r, uint32_t esp, uint32_t ret, Fn fn) {
    X86_MEM32(esp) = ret;
    ctx.eax = r.eax;
    ctx.ecx = r.ecx;
    ctx.edx = r.edx;
    ctx.ebx = r.ebx;
    ctx.esi = r.esi;
    ctx.edi = r.edi;
    ctx.esp = esp;
    fn(ctx, base);
    r.eax = ctx.eax;
    r.ecx = ctx.ecx;
    r.edx = ctx.edx;
    r.ebx = ctx.ebx;
    r.esi = ctx.esi;
    r.edi = ctx.edi;
}

void Flush(X86Context& ctx, uint8_t* base) {
    if (ctx.df) {  // not read here, but a callee's string ops would see it
        HOT_PATH(g_paths, 8);
        __imp__sub_00264604(ctx, base);
        return;
    }
    HOT_PATH(g_paths, 0);
    const uint32_t e = ctx.esp, E = e - 4, self = ctx.ecx, ebp_in = ctx.ebp;
    const uint32_t ebx_in = ctx.ebx, esi_in = ctx.esi, edi_in = ctx.edi;
    X86_MEM32(E) = ebp_in;
    X86_MEM32(E - 0x10) = ebx_in;
    X86_MEM32(E - 0x14) = esi_in;
    X86_MEM32(E - 0x18) = edi_in;
    ctx.ebp = E;
    Regs r{ctx.eax, ctx.ecx, ctx.edx, ebx_in, self, edi_in};

    // render states
    r.ebx = X86_MEM32(self + 0x4C74);
    r.ecx = X86_MEM32(r.ebx + 4);
    for (;;) {
        X86_MEM32(E - 4) = r.ebx;
        X86_MEM32(E - 8) = r.ecx;
        if (!r.ecx) break;
        HOT_PATH(g_paths, 1);
        r.edi = X86_MEM32(r.ebx);
        r.eax = uint32_t(int32_t(r.ebx - self - 0x4C80u) >> 3);
        r.edx = self + r.eax * 4 + 0x5660u;
        X86_MEM32(E - 0xC) = r.edx;
        if (X86_MEM32(r.edx) != r.edi) {
            r.eax = X86_MEM32(r.eax * 4 + 0x627450u);
            const int32_t rs = int32_t(r.eax);
            if (rs < 0x5C) {
                HOT_PATH(g_paths, 2);
                r.ebx = r.eax << 2;
                r.ecx = X86_MEM32(r.ebx + 0x47E6A8u);
                r.edx = r.edi;
                Call(ctx, base, r, E - 0x1C, 0x26465Bu, sub_00428280);
                ctx.ebp = E;
                X86_MEM32(r.ebx + kRenderState) = r.edi;
                r.ebx = X86_MEM32(E - 4);
            } else {
                r.ecx = 0x88u;
                if (rs < 0x88) {
                    r.ecx = X86_MEM32(r.eax * 4 + 0x47E488u);
                    X86_MEM32(kDirty) |= r.ecx;
                    X86_MEM32(r.eax * 4 + kRenderState) = r.edi;
                } else if (rs <= 0xA5) {
                    HOT_PATH(g_paths, 2);
                    const Setter& s = kRsSetters[rs - 0x88];
                    X86_MEM32(E - 0x1C) = r.edi;
                    Call(ctx, base, r, E - 0x20, s.ret, s.fn);
                    ctx.ebp = E;
                }
            }
            r.ecx = X86_MEM32(E - 0xC);
            r.eax = X86_MEM32(r.ebx);
            X86_MEM32(r.ecx) = r.eax;
            r.ecx = X86_MEM32(E - 8);
        }
        X86_MEM32(r.ebx + 4) = 0u;
        r.ebx = r.ecx;
        r.ecx = X86_MEM32(r.ecx + 4);
    }
    X86_MEM32(self + 0x4C74) = kSentinel;

    // texture stage states, two lists
    for (const StageList& l : kStageLists) {
        if (&l == &kStageLists[1]) X86_MEM32(self + 0x4C78) = kSentinel;
        r.edi = X86_MEM32(self + l.head);
        for (;;) {
            r.eax = X86_MEM32(r.edi + 4);
            X86_MEM32(E - 8) = r.eax;
            if (!r.eax) break;
            HOT_PATH(g_paths, 3);
            const int32_t n = int32_t(r.edi - self - l.nodes) >> 3;
            X86_MEM32(E - 0x1C) = l.per;  // push n, pop ecx: the divisor
            // Both lists have power-of-two widths. Keep the divisors constant so GCC
            // emits signed shifts/corrections instead of SDIV for every dirty node.
            const int32_t q = l.per == 16 ? n / 16 : n / 8;
            r.eax = uint32_t(q);
            r.ecx = uint32_t(q) << l.shift;
            r.ecx = uint32_t(int32_t(r.edi - r.ecx - self - l.nodes) >> 3);
            r.edx = (uint32_t(q) * l.per) + r.ecx;
            r.ebx = self + r.edx * 4 + l.cache;
            r.edx = X86_MEM32(r.edi);
            X86_MEM32(E - 4) = r.ebx;
            if (X86_MEM32(r.ebx) != r.edx) {
                r.ecx = X86_MEM32(r.ecx * 4 + l.table);
                X86_MEM32(E - 0xC) = r.ecx;
                const int32_t t = int32_t(r.ecx);
                if (t < 0xC) {
                    r.ebx = 1u << (r.eax & 31);
                    r.ecx = r.eax;
                    r.eax = (r.eax << 5) + uint32_t(t);
                    X86_MEM32(kDirty) |= r.ebx;
                    X86_MEM32(r.eax * 4 + kStageState) = r.edx;
                } else if (t < 0x16) {
                    r.ebx = X86_MEM32(r.ecx * 4 + 0x47E5A0u);
                    X86_MEM32(kDirty) |= r.ebx;
                    r.eax = (r.eax << 5) + r.ecx;
                    X86_MEM32(r.eax * 4 + kStageState) = r.edx;
                } else if (t >= 0x1C && t <= 0x1E) {
                    HOT_PATH(g_paths, 4);
                    static const Fn fns[3] = {sub_00428AF0, sub_00428C70, sub_00428CB0};
                    X86_MEM32(E - 0x1C) = r.edx;
                    X86_MEM32(E - 0x20) = r.eax;
                    Call(ctx, base, r, E - 0x24, l.ret[t - 0x1C], fns[t - 0x1C]);
                    ctx.ebp = E;
                } else if (t <= 0x1B) {
                    HOT_PATH(g_paths, 4);
                    X86_MEM32(E - 0x1C) = r.edx;
                    X86_MEM32(E - 0x20) = r.ecx;
                    X86_MEM32(E - 0x24) = r.eax;
                    Call(ctx, base, r, E - 0x28, l.ret[3], sub_00428C00);
                    ctx.ebp = E;
                }
                r.eax = X86_MEM32(r.edi);
                r.ecx = X86_MEM32(E - 4);
                X86_MEM32(r.ecx) = r.eax;
            }
            X86_MEM32(r.edi + 4) = 0u;
            r.edi = X86_MEM32(E - 8);
        }
    }

    // vertex streams
    r.ebx = 0;
    X86_MEM32(self + 0x4C7C) = kSentinel;
    if (X86_MEM32(self + 0x5BD8)) {
        r.edi = self + 0x5B70;
        do {
            HOT_PATH(g_paths, 5);
            r.eax = X86_MEM32(r.edi - 0x20);
            bool same = r.eax == X86_MEM32(r.edi);
            if (same) {
                r.eax = X86_MEM32(r.edi - 0x1C);
                same = r.eax == X86_MEM32(r.edi + 4);
            }
            if (!same) {
                r.eax = X86_MEM32(r.edi - 0x20);
                X86_MEM32(r.edi) = r.eax;
                r.eax = X86_MEM32(r.edi - 0x1C);
                X86_MEM32(E - 0x1C) = r.eax;
                X86_MEM32(E - 0x20) = X86_MEM32(r.edi - 0x20);
                X86_MEM32(r.edi + 4) = r.eax;
                X86_MEM32(E - 0x24) = r.ebx;
                Call(ctx, base, r, E - 0x28, 0x264ABAu, sub_00427CE0);
                ctx.ebp = E;
            }
            r.ebx++;
            r.edi += 8;
        } while (r.ebx < X86_MEM32(self + 0x5BD8));
    }
    r.ebx = X86_MEM32(self + 0x5BD8);
    if (r.ebx < X86_MEM32(self + 0x5BDC)) {
        r.edi = self + r.ebx * 8 + 0x5B50;
        do {
            HOT_PATH(g_paths, 5);
            r.eax = 0;
            r.ecx = 0;
            X86_MEM32(E - 0x1C) = 0u;
            X86_MEM32(E - 0x20) = 0u;
            X86_MEM32(E - 0x24) = r.ebx;
            X86_MEM32(r.edi) = 0u;
            X86_MEM32(r.edi + 4) = 0u;
            X86_MEM32(r.edi + 0x20) = 0u;
            X86_MEM32(r.edi + 0x24) = 0u;
            Call(ctx, base, r, E - 0x28, 0x264AF2u, sub_00427CE0);
            ctx.ebp = E;
            r.ebx++;
            r.edi += 8;
        } while (r.ebx < X86_MEM32(self + 0x5BDC));
    }
    r.eax = X86_MEM32(self + 0x5BD8);
    X86_MEM32(self + 0x5BDC) = r.eax;

    // index buffer
    r.eax = X86_MEM32(self + 0x5B90);
    if (r.eax) {
        r.ecx = self + 0x5B94;
        bool same = r.eax == X86_MEM32(r.ecx);
        if (same) {
            r.edx = X86_MEM32(self + 0x5BE0);
            same = r.edx == X86_MEM32(self + 0x5BE4);
        }
        if (!same) {
            HOT_PATH(g_paths, 6);
            X86_MEM32(r.ecx) = r.eax;
            r.ecx = X86_MEM32(self + 0x5BE0);
            X86_MEM32(E - 0x1C) = r.ecx;
            X86_MEM32(E - 0x20) = r.eax;
            X86_MEM32(self + 0x5BE4) = r.ecx;
            Call(ctx, base, r, E - 0x24, 0x264B41u, sub_00424630);
            ctx.ebp = E;
        }
    }

    // vertex shader
    r.eax = self + 0x5BEC;
    r.esi = X86_MEM32(self + 0x5BE8);
    if (r.esi != X86_MEM32(r.eax)) {
        HOT_PATH(g_paths, 7);
        X86_MEM32(E - 0x1C) = r.esi;
        X86_MEM32(r.eax) = r.esi;
        Call(ctx, base, r, E - 0x20, 0x264B59u, sub_004280E0);
    }

    ctx.eax = r.eax;
    ctx.ecx = r.ecx;
    ctx.edx = r.edx;
    ctx.ebx = ebx_in;
    ctx.esi = esi_in;
    ctx.edi = edi_in;
    ctx.ebp = ebp_in;
    ctx.esp = e + 4;
}

}  // namespace

#ifndef CT_VERIFY_HOT
X86_FUNC(sub_00264604) { Flush(ctx, base); }
#else
X86_FUNC(sub_00264604) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0x28, 0x30);  // the frame down to the lowest pushed argument; the callees' frames below
    ranges.Add(ctx.ecx + 0x4C70, 0xF80);
    ranges.Add(kDirty, kStageState + 0x800 - kDirty);
    hot::VerifyAll("sub_00264604", ctx, base, Flush, __imp__sub_00264604, ranges, calls, bad, &g_paths);
}
#endif
#endif  // CT_IMAGE_SC3
