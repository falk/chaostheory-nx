// SC3 00011674. Both callbacks return this in EAX and leave ECX alone.
// 00188D91 has no other effects. 0022FFB5 initializes a 16-byte record
// and sets XMM0. Every iteration pushes the same return PC.
static inline bool ConstructArray(X86Context& ctx, uint8_t* base, uint32_t sp) {
    if (sp < 12 || sp > 0xffffffebu) return false;
    const uint32_t count = X86_MEM32(sp + 12);
    if (count <= 1 || count >= 0x80000000u) return false;
    const uint32_t target = X86_MEM32(sp + 16);
    const uint32_t first = X86_MEM32(sp + 4), stride = X86_MEM32(sp + 8);
    if (target == 0x0022FFB5u) {
        // A store to the stack arguments or the source constant could
        // change a subsequent iteration. Keep all such cases sequential.
        const uint64_t end = uint64_t(first) + uint64_t(count) * 16;
        if (stride != 16 || end > 0x100000000ull ||
            (end > sp - 12 && first < sp + 20) ||
            (end > 0x48FBD0 && first < 0x48FBD4)) return false;
    } else if (target != 0x00188D91u) {
        return false;
    }
    X86_MEM32(sp - 4) = ctx.esi;
    X86_MEM32(sp - 8) = ctx.edi;
    X86_MEM32(sp - 12) = 0x1168A;
    if (target == 0x0022FFB5u) {
        const uint32_t w = X86_MEM32(0x48FBD0u);
        ctx.xmm[0] = x86_xm((x86_v4u){w, 0, 0, 0});
        const uint32_t item[4] = {0x4DBA88u, 0, 0, w};
        for (uint32_t j = 0; j < count; ++j)
            __builtin_memcpy(base + first + j * 16u, item, sizeof(item));
    }
    ctx.last_icall = target;
    ctx.eax = ctx.ecx = first + (count - 1) * stride;
    ctx.esp = sp + 20;
    return true;
}
