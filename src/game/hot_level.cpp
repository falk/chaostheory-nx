// Native forms around sc3.xbe's level tick and the actor sort of its collision queries, from the steady mission
// profile of the console (game thread):
//   sub_00220DB0  cdecl (const AActor** a, const AActor** b): the qsort comparison of the actor lists the collision
//                 queries return (sub_00221104 sorts the list at this+0x40 with the CRT's qsort): the three floats at
//                 +0xE8, +0xEC and +0xF0 compared in turn (1 / -1 at the first that is greater), equal ones by the
//                 actor's index in its level's Actors (FindItem, sub_001F4237, on XLevel at actor +0x7C: a linear search
//                 of the whole list, twice a comparison). Most comparisons of a mission are ties, so the search was
//                 about 1.4% of the game thread. Here each sort remembers the index of every actor it looked up: the
//                 list cannot change while qsort runs (the comparison only reads), so the first search of an actor
//                 is the answer to all the others. Registers, xmm0 and the stack bytes are the original's
//                 (CT_VERIFY_HOT compares every call).
//   sub_00221104  thiscall: collects and sorts that list; wrapped to open a new sort for the memo above.
//   sub_001FDF8D  thiscall (DeltaSeconds), ret 4: the actor call ULevel::Tick (sub_001F80D5) makes on every live
//                 actor after the ticks (vtable +0x20C; 215 of the 237 actor vtables have this one): clears bit 6 of
//                 +0x2E and stores a constant at +0x260. ULevel::Tick's own time was the cache miss on each actor's
//                 flags (+0x28) in its loops: called from that loop (return address 0x1F82CB, the loop's index in ebx,
//                 the level in esi) it asks for the lines of the actor eight places on, so the loop finds them there.
//   sub_001F77C1, sub_000A9ADC: AActor::Tick and the other common Tick (vtable +0xB0, 153 of the 237): called from the
//                 tick loop (return address 0x1F8242, index in ebx, level in esi) they ask for the next four actors'
//                 lines first, then run the original (the guest sees no difference: prefetches only).
#ifdef CT_IMAGE_SC3

#include "game/hot_paths.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_00220DB0);
X86_EXTERN_FUNC(__imp__sub_00221104);
X86_EXTERN_FUNC(__imp__sub_001FDF8D);
X86_EXTERN_FUNC(__imp__sub_001F77C1);
X86_EXTERN_FUNC(__imp__sub_000A9ADC);

namespace {

// ---- the sort's FindItem results

using hot::Find32;

struct Found {
    uint32_t gen = 0;    // the sort that filled it, 0 none
    uint32_t level = 0;  // the array's owner
    uint32_t actor = 0;
    uint32_t data = 0;   // the array as it was then (a guard only: it cannot change within a sort)
    int32_t count = 0;
    int32_t at = 0;      // Find32's answer: the slot, or count when not there
};
constexpr uint32_t kFoundSlots = 4096;  // a power of two; a sort that would fill half of it searches the rest
Found g_found[kFoundSlots];
uint32_t g_gen = 1;     // the current sort
uint32_t g_filled = 0;  // entries of the current sort
int g_sorting = 0;      // inside sub_00221104 (the game thread's; the comparison is called from there only)

// FindItem's answer for actor in the array of level (data, count > 0): the slot or count
int32_t SlotOf(uint8_t* base, uint32_t level, uint32_t actor, uint32_t data, int32_t count) {
    if (!g_sorting) return Find32(X86_PTR(uint8_t, data), count, actor);
    uint32_t h = (actor * 0x9E3779B1u ^ level * 0x85EBCA6Bu) >> 20;  // 12 bits
    for (uint32_t probe = 0; probe < 16; probe++, h = (h + 1) & (kFoundSlots - 1)) {
        Found& f = g_found[h];
        if (f.gen != g_gen) {
            const int32_t at = Find32(X86_PTR(uint8_t, data), count, actor);
            if (g_filled * 2 < kFoundSlots) {
                f = Found{g_gen, level, actor, data, count, at};
                g_filled++;
            }
            return at;
        }
        if (f.actor == actor && f.level == level && f.data == data && f.count == count) return f.at;
    }
    return Find32(X86_PTR(uint8_t, data), count, actor);
}

// FindItem (sub_001F4237) of item in owner's array as hot_tarray.cpp's native form leaves it, its frame at e (the
// return address there): eax the slot or -1, ecx the slot looked at last (+4 when not there; untouched for an empty
// array), edx the count, the pushed esi below e
inline void FindItem(X86Context& ctx, uint8_t* base, uint32_t e, uint32_t owner, uint32_t item, uint32_t esi) {
    const int32_t count = int32_t(X86_MEM32(owner + 0x2C));
    X86_MEM32(e - 4) = esi;
    ctx.edx = uint32_t(count);
    ctx.ecx = owner;
    int32_t found = -1;
    if (count > 0) {
        uint32_t data;
        std::memcpy(&data, X86_PTR(uint8_t, owner + 0x28), 4);
        const int32_t i = SlotOf(base, owner, item, data, count);
        if (i < count) found = i;
        ctx.ecx = data + uint32_t(i) * 4;
    }
    ctx.eax = uint32_t(found);
}

void Compare(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp;
    const uint32_t a = X86_MEM32(X86_MEM32(e + 4)), b = X86_MEM32(X86_MEM32(e + 8));
    const uint32_t esi_in = ctx.esi;
    X86_MEM32(e - 4) = esi_in;  // push esi
    uint32_t result;
    for (uint32_t off = 0xE8;; off += 4) {
        // movss xmm0, [a + off]; comiss xmm0, [b + off]; jnbe: 1
        const float fa = X86_MEMF32(a + off), fb = X86_MEMF32(b + off);
        ctx.ecx = a + off;
        ctx.edx = b + off;
        if (fa > fb) {
            ctx.xmm[0] = x86_xm(x86_v4u{X86_MEM32(a + off), 0u, 0u, 0u});
            result = 1;
            break;
        }
        // movss xmm0, [b + off]; comiss xmm0, [a + off]; jnbe: -1
        ctx.xmm[0] = x86_xm(x86_v4u{X86_MEM32(b + off), 0u, 0u, 0u});
        if (fb > fa) {
            result = 0xFFFFFFFFu;
            break;
        }
        if (off == 0xF0) {
            // push edi, push a, call FindItem(XLevel of a); push b, call FindItem(XLevel of b)
            X86_MEM32(e - 8) = ctx.edi;
            X86_MEM32(e - 12) = a;
            X86_MEM32(e - 16) = 0x220E2Bu;
            const uint32_t level_a = X86_MEM32(a + 0x7C);
            FindItem(ctx, base, e - 16, level_a, a, b);
            const int32_t ia = int32_t(ctx.eax);
            X86_MEM32(e - 12) = b;
            X86_MEM32(e - 16) = 0x220E36u;
            const uint32_t level_b = X86_MEM32(b + 0x7C);
            FindItem(ctx, base, e - 16, level_b, b, b);
            const int32_t ib = int32_t(ctx.eax);
            // jle: ecx = (ia >= ib) - 1, eax = ecx; else eax = 1
            result = 1;
            if (ia <= ib) result = ctx.ecx = ia >= ib ? 0u : 0xFFFFFFFFu;
            break;
        }
    }
    ctx.eax = result;
    ctx.esi = esi_in;
    ctx.esp = e + 4;
}

void Sort(X86Context& ctx, uint8_t* base) {
    if (++g_gen == 0) {  // wrapped: no entry may look current
        for (Found& f : g_found) f.gen = 0;
        g_gen = 1;
    }
    g_filled = 0;
    g_sorting++;
    __imp__sub_00221104(ctx, base);
    g_sorting--;
}

// ---- the level tick's actor loops

// the lines of Actors[i] the tick loops read (the vtable pointer, the flags at +0x28) and the one +0x260 writes
inline void PrefetchActor(uint8_t* base, uint32_t level, uint32_t i, bool post) {
    if (int32_t(i) >= int32_t(X86_MEM32(level + 0x2C))) return;
    const uint32_t actor = X86_MEM32(X86_MEM32(level + 0x28) + i * 4);
    if (!actor) return;
    __builtin_prefetch(X86_PTR(uint8_t, actor));
    __builtin_prefetch(X86_PTR(uint8_t, actor + 0x28));
    if (post) __builtin_prefetch(X86_PTR(uint8_t, actor + 0x260), 1);
}

void PostTick(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, actor = ctx.ecx;
    if (X86_MEM32(e) == 0x1F82CBu) PrefetchActor(base, ctx.esi, ctx.ebx + 8, true);
    // movss xmm0, [0x480670]; and byte [ecx+0x2E], 0xBF; movss [ecx+0x260], xmm0; ret 4
    const uint32_t v = X86_MEM32(0x480670u);
    ctx.xmm[0] = x86_xm(x86_v4u{v, 0u, 0u, 0u});
    X86_MEM8(actor + 0x2E) &= 0xBF;
    X86_MEM32(actor + 0x260) = v;
    ctx.esp = e + 8;
}

inline void TickPrefetch(X86Context& ctx, uint8_t* base) {
    if (X86_MEM32(ctx.esp) == 0x1F8242u)
        for (uint32_t k = 1; k <= 4; k++) PrefetchActor(base, ctx.esi, ctx.ebx + k, false);
}

}  // namespace

X86_FUNC(sub_00221104) { Sort(ctx, base); }
X86_FUNC(sub_001F77C1) {
    TickPrefetch(ctx, base);
    __imp__sub_001F77C1(ctx, base);
}
X86_FUNC(sub_000A9ADC) {
    TickPrefetch(ctx, base);
    __imp__sub_000A9ADC(ctx, base);
}
#ifndef CT_VERIFY_HOT
X86_FUNC(sub_00220DB0) { Compare(ctx, base); }
X86_FUNC(sub_001FDF8D) { PostTick(ctx, base); }
#else
X86_FUNC(sub_00220DB0) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0x20, 0x28);
    hot::VerifyAll("sub_00220DB0", ctx, base, Compare, __imp__sub_00220DB0, ranges, calls, bad, nullptr);
}
X86_FUNC(sub_001FDF8D) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0x10, 0x18);
    ranges.Add(ctx.ecx + 0x2C, 4);
    ranges.Add(ctx.ecx + 0x260, 4);
    hot::VerifyAll("sub_001FDF8D", ctx, base, PostTick, __imp__sub_001FDF8D, ranges, calls, bad, nullptr);
}
#endif
#endif  // CT_IMAGE_SC3
