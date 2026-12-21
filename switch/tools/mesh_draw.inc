// SC3 USA. Preserve guest-visible stack and register values at the two
// native boundaries: hot_state.cpp and D3DDevice_DrawIndexedVertices.
static inline void MeshIndexed(X86Context& ctx, uint8_t* base) {
    const uint32_t kind = X86_MEM32(ctx.esp + 4);
    X86_MEM32(ctx.esp - 4) = ctx.esi;
    ctx.esp -= 4;
    ctx.eax = kind;
    ctx.esi = X86_MEM32(0x53B7E4u + 4 * kind);
    if (ctx.esi) {
        ctx.ecx = X86_MEM32(ctx.ecx + 0x1A0);
        ctx.esp -= 4;
        X86_MEM32(ctx.esp) = 0x269BF4;
        sub_00264604(ctx, base);

        // The flush can rebind the index buffer. Never use the last draw's
        // binding or infer the index count from a cached material.
        const uint32_t sp = ctx.esp;
        ctx.ecx = X86_MEM32(0x4344C4);
        X86_MEM32(sp - 4) = ctx.ecx + 2 * X86_MEM32(sp + 12);
        const uint32_t rule = 0x47E818u + 8 * ctx.esi;
        ctx.eax = X86_MEM32(rule) * X86_MEM32(sp + 16) + X86_MEM32(rule + 4);
        X86_MEM32(sp - 8) = ctx.eax;
        X86_MEM32(sp - 12) = ctx.esi;
        X86_MEM32(sp - 16) = 0x269C1C;
        ctx.esp = sp - 16;
        sub_0042F500(ctx, base);
    }
    ctx.esi = X86_MEM32(ctx.esp);
    ctx.esp += 28;
}

// The section descriptor has two layouts. Preserve the exact order of
// the four 16-bit reads and pushes, including the two range arguments
// the usual indexed method ignores. A different virtual target needs them.
template <bool Alternate>
static inline void DrawMeshSection(X86Context& ctx, uint8_t* base) {
    const uint32_t sp = ctx.esp, mesh = ctx.ecx;
    const uint32_t section = X86_MEM32(mesh + 0x1C);
    ctx.edx = X86_MEM32(sp + 4);
    X86_MEM32(sp - 4) = ctx.esi;
    ctx.esi = X86_MEM32(ctx.edx);
    X86_MEM32(sp - 8) = ctx.edi;
    X86_MEM32(sp - 12) = X86_MEM16(section + (Alternate ? 6 : 20));
    X86_MEM32(sp - 16) = X86_MEM16(section + (Alternate ? 4 : 18));
    ctx.edi = X86_MEM16(section + (Alternate ? 18 : 14));
    ctx.eax = X86_MEM16(section + (Alternate ? 2 : 16));
    X86_MEM32(sp - 20) = ctx.edi;
    X86_MEM32(sp - 24) = ctx.eax;
    X86_MEM32(sp - 28) = X86_MEM32(mesh + 0x20);
    ctx.ecx = ctx.edx;
    const uint32_t target = X86_MEM32(ctx.esi + 0x48);
    X86_MEM32(sp - 32) = Alternate ? 0x1A1BBC : 0x196545;
    ctx.esp = sp - 32;
    if (target == 0x269BD9) {
        ctx.last_icall = target;
        MeshIndexed(ctx, base);
    } else {
        static uint64_t site;
        x86_icall_site(ctx, base, target, &site);
    }
    ctx.edi = X86_MEM32(ctx.esp);
    ctx.esi = X86_MEM32(ctx.esp + 4);
    ctx.esp += 16;
}
