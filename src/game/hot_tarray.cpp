// Native forms of sc3.xbe's small Unreal container and class loops, near the top of a gameplay profile: each is a
// short leaf loop that the translated code runs with every flag kept and the registers passed through the context
// on each call. The results, the registers and the stack bytes left behind are the original's (CT_VERIFY_HOT
// compares them on every call).
//   sub_001F4237  index of a pointer in a TArray<T*> member (data at this+0x28, count at this+0x2C), or -1; the
//                 collision code calls it twice per actor pair
//   sub_000126AB  UObject::IsA: the class (this+0x24) and its supers (+0x28) searched for the argument
//   sub_000A1C15  TArray::AddUniqueItem: one native search, then the original append helper on a miss
#ifdef CT_IMAGE_SC3
#ifdef __aarch64__
#include <arm_neon.h>
#endif

#include "game/hot_paths.h"
#include "game/hot_search_profile.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_001F4237);
X86_EXTERN_FUNC(__imp__sub_000126AB);
X86_EXTERN_FUNC(__imp__sub_000A1C15);
X86_EXTERN_FUNC(sub_0003A3E0);

namespace hot {
namespace {
typedef uint32_t u4 __attribute__((vector_size(16)));

// any lane of a compare mask set: on AArch64 the lanes narrowed to 16 bits and read as one 64-bit value (a single
// move from the vector unit instead of one per lane)
inline bool AnyLane(u4 m) {
#ifdef __aarch64__
    return vget_lane_u64(vreinterpret_u64_u16(vmovn_u32(uint32x4_t(m))), 0) != 0;
#else
    return (m[0] | m[1]) | (m[2] | m[3]);
#endif
}

// m is a nonempty comparison mask. The low-address lane is the first match;
// narrowing its all-one bits gives sixteen consecutive bits per lane.
inline int32_t FirstLane(u4 m) {
#ifdef __aarch64__
    const uint64_t bits = vget_lane_u64(vreinterpret_u64_u16(vmovn_u32(uint32x4_t(m))), 0);
    return int32_t(__builtin_ctzll(bits) / 16);
#else
    for (int32_t i = 0; i < 4; ++i)
        if (m[i]) return i;
    return 4;
#endif
}

}  // namespace

// the first of n 32-bit slots at p equal to v, else n: sixteen at a time with one test, then four at a time (NEON),
// the first matching vector and lane selected from the masks without rereading it
int32_t Find32(const uint8_t* p, int32_t n, uint32_t v) {
    int32_t i = 0;
    const u4 want = {v, v, v, v};
    for (; i + 16 <= n; i += 16) {
        const uint8_t* q = p + size_t(i) * 4;
        u4 a, b, c, d;
        std::memcpy(&a, q, 16);
        std::memcpy(&b, q + 16, 16);
        std::memcpy(&c, q + 32, 16);
        std::memcpy(&d, q + 48, 16);
        const u4 ma = a == want, mb = b == want, mc = c == want, md = d == want;
        if (AnyLane((ma | mb) | (mc | md))) {
            if (AnyLane(ma)) return i + FirstLane(ma);
            if (AnyLane(mb)) return i + 4 + FirstLane(mb);
            if (AnyLane(mc)) return i + 8 + FirstLane(mc);
            return i + 12 + FirstLane(md);
        }
    }
    for (; i + 4 <= n; i += 4) {
        u4 x;
        std::memcpy(&x, p + size_t(i) * 4, 16);
        const u4 mask = x == want;
        if (AnyLane(mask)) return i + FirstLane(mask);
    }
    for (; i < n; i++) {
        uint32_t x;
        std::memcpy(&x, p + size_t(i) * 4, 4);
        if (x == v) return i;
    }
    return n;
}

}  // namespace hot

namespace {

using hot::Find32;

// [esp+4] the item; ecx the owner. Leaves edx the count, ecx the slot looked at last (+4 when not found), and the
// pushed esi below the return address
void FindItem(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, owner = ctx.ecx;
    const int32_t count = int32_t(X86_MEM32(owner + 0x2C));
    const uint32_t item = X86_MEM32(e + 4);
    X86_MEM32(e - 4) = ctx.esi;
    ctx.edx = uint32_t(count);
    int32_t found = -1;
    if (count > 0) {
        const uint32_t data = X86_MEM32(owner + 0x28);
        const int32_t i = Find32(X86_PTR(uint8_t, data), count, item);
        if (i < count) found = i;
        ctx.ecx = data + uint32_t(i) * 4;
    }
    ctx.eax = uint32_t(found);
    ctx.esp = e + 8;
}

void IsA(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, want = X86_MEM32(e + 4);
    uint32_t c = X86_MEM32(ctx.ecx + 0x24), r = want == 0;
    for (; c; c = X86_MEM32(c + 0x28))
        if (c == want) {
            r = 1;
            break;
        }
    ctx.eax = r;
    ctx.esp = e + 8;
}

// [esp+4] points at the item; ecx the array (data, count)
void AddUniqueItem(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, arr = ctx.ecx, at = X86_MEM32(e + 4);
    // Preserve the original's store/read order, including items or array headers
    // that alias its saved-register slots.
    X86_MEM32(e - 4) = ctx.ebx;
    X86_MEM32(e - 8) = ctx.esi;
    const int32_t count = int32_t(X86_MEM32(arr + 4));
    X86_MEM32(e - 12) = ctx.edi;
    ctx.ebx = at;
    ctx.esi = uint32_t(count);
    ctx.eax = 0;
    if (count > 0) {
        const uint32_t item = X86_MEM32(at), data = X86_MEM32(arr);
        ctx.edi = item;
        const int32_t i = Find32(X86_PTR(uint8_t, data), count, item);
        ctx.eax = uint32_t(i);
        ctx.edx = data + uint32_t(i) * 4;
        if (i < count) {
            ctx.esp = e - 12;
            goto done;
        }
    }
    // Enter the same append helper with the same guest frame and registers as
    // the original's miss path. It handles growth and reads *at after growing.
    X86_MEM32(e - 16) = at;
    X86_MEM32(e - 20) = 0xA1C3Bu;
    ctx.esp = e - 20;
    sub_0003A3E0(ctx, base);
done:
    ctx.edi = X86_MEM32(ctx.esp);
    ctx.esi = X86_MEM32(ctx.esp + 4);
    ctx.ebx = X86_MEM32(ctx.esp + 8);
    ctx.esp += 20;  // three pops, return address, argument
}

#ifdef CT_VERIFY_HOT
void Verify(const char* name, X86Context& ctx, uint8_t* base, void (*native)(X86Context&, uint8_t*),
            void (*original)(X86Context&, uint8_t*), std::atomic<uint64_t>& calls, std::atomic<uint64_t>& bad) {
    hot::Ranges ranges;
    ranges.Add(ctx.esp - 0x40, 0x48);
    hot::VerifyAll(name, ctx, base, native, original, ranges, calls, bad, nullptr);
}
#endif

}  // namespace

#ifndef CT_VERIFY_HOT
X86_FUNC(sub_001F4237) {
#ifdef CT_PROFILE_SEARCHES
    const uint32_t caller = X86_MEM32(ctx.esp);
    const int32_t count = int32_t(X86_MEM32(ctx.ecx + 0x2C));
#endif
    FindItem(ctx, base);
#ifdef CT_PROFILE_SEARCHES
    hot::RecordSearch(0x001F4237, caller, count, ctx.eax);
#endif
}
X86_FUNC(sub_000126AB) { IsA(ctx, base); }
X86_FUNC(sub_000A1C15) {
#ifdef CT_PROFILE_SEARCHES
    const uint32_t caller = X86_MEM32(ctx.esp);
    const int32_t count = int32_t(X86_MEM32(ctx.ecx + 4));
#endif
    AddUniqueItem(ctx, base);
#ifdef CT_PROFILE_SEARCHES
    hot::RecordSearch(0x000A1C15, caller, count, ctx.eax);
#endif
}
#else
X86_FUNC(sub_001F4237) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    Verify("sub_001F4237", ctx, base, FindItem, __imp__sub_001F4237, calls, bad);
}
X86_FUNC(sub_000126AB) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    Verify("sub_000126AB", ctx, base, IsA, __imp__sub_000126AB, calls, bad);
}
// Appending twice can reallocate the array and repeat side effects: only calls
// that find their item are compared here; the host differential test covers misses.
X86_FUNC(sub_000A1C15) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    const uint32_t arr = ctx.ecx, item = X86_MEM32(X86_MEM32(ctx.esp + 4));
    const int32_t count = int32_t(X86_MEM32(arr + 4));
    const x86_u32u* slot = X86_PTR(x86_u32u, X86_MEM32(arr));
    bool there = false;
    for (int32_t i = 0; i < count && !there; i++) there = slot[i] == item;
    if (there) Verify("sub_000A1C15", ctx, base, AddUniqueItem, __imp__sub_000A1C15, calls, bad);
    else __imp__sub_000A1C15(ctx, base);
}
#endif
#endif  // CT_IMAGE_SC3
