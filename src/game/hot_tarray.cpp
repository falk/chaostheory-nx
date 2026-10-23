// Native forms of sc3.xbe's small Unreal container and class loops, near the top of a gameplay profile: each is a
// short leaf loop that the translated code runs with every flag kept and the registers passed through the context
// on each call. The results, the registers and the stack bytes left behind are the original's (CT_VERIFY_HOT
// compares them on every call).
//   sub_001F4237  index of a pointer in a TArray<T*> member (data at this+0x28, count at this+0x2C), or -1; the
//                 collision code calls it twice per actor pair
//   sub_000126AB  UObject::IsA: the class (this+0x24) and its supers (+0x28) searched for the argument
//   sub_000A1C15  TArray::AddUniqueItem: the search, natively when the item is there; a new item goes to the
//                 original, which searches again and appends it
#ifdef CT_IMAGE_SC3
#include "game/hot_paths.h"
#include "game/hot_verify.h"

X86_EXTERN_FUNC(__imp__sub_001F4237);
X86_EXTERN_FUNC(__imp__sub_000126AB);
X86_EXTERN_FUNC(__imp__sub_000A1C15);

namespace {

typedef uint32_t u4 __attribute__((vector_size(16)));

// the first of n 32-bit slots at p equal to v, else n: four at a time (NEON), the matching lane then found singly
int32_t Find32(const uint8_t* p, int32_t n, uint32_t v) {
    int32_t i = 0;
    const u4 want = {v, v, v, v};
    for (; i + 4 <= n; i += 4) {
        u4 x;
        std::memcpy(&x, p + size_t(i) * 4, 16);
        const u4 eq = x == want;
        if ((eq[0] | eq[1]) | (eq[2] | eq[3])) break;
    }
    for (; i < n; i++) {
        uint32_t x;
        std::memcpy(&x, p + size_t(i) * 4, 4);
        if (x == v) return i;
    }
    return n;
}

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
    const int32_t count = int32_t(X86_MEM32(arr + 4));
    if (count > 0) {
        const uint32_t item = X86_MEM32(at), data = X86_MEM32(arr);
        if (const int32_t i = Find32(X86_PTR(uint8_t, data), count, item); i < count) {
            X86_MEM32(e - 4) = ctx.ebx;
            X86_MEM32(e - 8) = ctx.esi;
            X86_MEM32(e - 12) = ctx.edi;
            ctx.eax = uint32_t(i);
            ctx.edx = data + uint32_t(i) * 4;
            ctx.esp = e + 8;
            return;
        }
    }
    __imp__sub_000A1C15(ctx, base);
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
X86_FUNC(sub_001F4237) { FindItem(ctx, base); }
X86_FUNC(sub_000126AB) { IsA(ctx, base); }
X86_FUNC(sub_000A1C15) { AddUniqueItem(ctx, base); }
#else
X86_FUNC(sub_001F4237) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    Verify("sub_001F4237", ctx, base, FindItem, __imp__sub_001F4237, calls, bad);
}
X86_FUNC(sub_000126AB) {
    static std::atomic<uint64_t> calls{0}, bad{0};
    Verify("sub_000126AB", ctx, base, IsA, __imp__sub_000126AB, calls, bad);
}
// a new item would be appended twice (by the original the native form calls, then by the reference run): only
// calls that find their item are compared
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
