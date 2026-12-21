// SC3 00278534 queues one dirty state before dispatching the pass.
// Lists are guest-owned. Never cache the next link or queue a node twice.
static inline void BindMeshPass(X86Context& ctx, uint8_t* base) {
    const uint32_t sp = ctx.esp, renderer = ctx.ecx;
    const uint32_t device = X86_MEM32(renderer + 0x1A0);
    const uint32_t table = X86_MEM8(device + 0x4788) ? 0x4DE618u : 0x4DE60Cu;
    X86_MEM32(sp - 4) = ctx.esi;
    X86_MEM32(sp - 8) = ctx.edi;
    ctx.edi = X86_MEM32(sp + 8);
    ctx.esi = X86_MEM32(table + 4 * X86_MEM32(ctx.edi + 0x10));
    const uint32_t node = device + 0x4C88;
    ctx.edx = device;
    X86_MEM32(node) = ctx.esi;
    if (!X86_MEM32(node + 4)) {
        ctx.edx = device + 0x4C74;
        ctx.esi = X86_MEM32(ctx.edx);
        X86_MEM32(node + 4) = ctx.esi;
        X86_MEM32(ctx.edx) = node;
    }
    ctx.esp = sp - 8;
    if (X86_MEM32(renderer + 0x50) == 1) {
        ctx.eax = X86_MEM32(X86_MEM32(sp + 4) + 0x48);
        ctx.edx = X86_MEM32(ctx.eax);
        X86_MEM32(sp - 12) = ctx.edi;
        X86_MEM32(sp - 16) = renderer;
        ctx.ecx = ctx.eax;
        const uint32_t target = X86_MEM32(ctx.edx + 0x84);
        X86_MEM32(sp - 20) = 0x278590;
        ctx.esp = sp - 20;
        static uint64_t site;
        x86_icall_site(ctx, base, target, &site);
    } else {
        const uint32_t pass = X86_MEM32(renderer + 0x54);
        if (pass == 1 || pass == 2) {
            X86_MEM32(sp - 12) = X86_MEM32(X86_MEM32(sp + 4) + 0x48);
            X86_MEM32(sp - 16) = ctx.edi;
            X86_MEM32(sp - 20) = renderer;
            X86_MEM32(sp - 24) = pass == 1 ? 0x2785B9 : 0x2785A9;
            ctx.esp = sp - 24;
            if (pass == 1) sub_0027C3A1(ctx, base);
            else sub_0027C4C2(ctx, base);
            ctx.esp += 12;
        } else {
            ctx.eax = pass - 2;
        }
    }
    ctx.edi = X86_MEM32(ctx.esp);
    ctx.esi = X86_MEM32(ctx.esp + 4);
    ctx.esp += 20;
}

// Material method 001C5436. Other renderers may implement +BC differently.
static inline void DispatchMeshPass(X86Context& ctx, uint8_t* base) {
    const uint32_t sp = ctx.esp;
    X86_MEM32(sp - 4) = X86_MEM32(sp + 8);
    ctx.eax = X86_MEM32(sp + 4);
    ctx.edx = X86_MEM32(ctx.eax);
    X86_MEM32(sp - 8) = ctx.ecx;
    ctx.ecx = ctx.eax;
    const uint32_t target = X86_MEM32(ctx.edx + 0xBC);
    X86_MEM32(sp - 12) = 0x1C5449;
    ctx.esp = sp - 12;
    if (target == 0x278534) {
        ctx.last_icall = target;
        BindMeshPass(ctx, base);
    } else {
        static uint64_t site;
        x86_icall_site(ctx, base, target, &site);
    }
    ctx.esp += 12;
}
