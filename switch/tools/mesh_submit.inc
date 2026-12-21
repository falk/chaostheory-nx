// SC3 001C539B snapshots six material slots on the guest stack. The
// overlay check at 001C62C9 has one slot and can call the six-slot check.
// A callback can change later slots, the saved registers or the frame.
template <bool Overlay>
static inline void CheckMeshSlots(X86Context& ctx, uint8_t* base) {
    constexpr uint32_t count = Overlay ? 1 : 6;
    constexpr uint32_t bytes = count * 4;
    constexpr uint32_t offsets[] = {0x48, 0x50, 0x58, 0x64, 0x68, 0x60};
    const uint32_t frame = ctx.esp - 4;
    X86_MEM32(frame) = ctx.ebp;
    if constexpr (Overlay) {
        X86_MEM32(frame - 4) = ctx.ecx;
        const uint32_t child = X86_EMEM32(X86_EP(ctx.ecx, 0x48));
        X86_MEM32(frame - 8) = ctx.esi;
        X86_MEM32(frame - 4) = child;
    } else {
        for (unsigned i = 0; i < count; ++i) {
            uint32_t child = X86_EMEM32(X86_EP(ctx.ecx, offsets[i]));
            if (i == count - 1) X86_MEM32(frame - bytes - 4) = ctx.esi;
            X86_EMEM32(X86_EP(frame, i * 4 - bytes)) = child;
        }
    }
    uint32_t bp = frame, sp = frame - bytes - 4, i = 0;
    uint32_t object = ctx.ecx, table = ctx.edx;
    bool accepted = true;
    do {
        uint32_t child = X86_MEM32(bp + i * 4 - bytes);
        if (child) {
            object = child;
            table = X86_MEM32(child);
            uint32_t t = X86_EMEM32(X86_EP(table, 0x78));
            X86_MEM32(sp - 4) = Overlay ? 0x1C62E8u : 0x1C53DAu;
            if (t == 0x17A9E6u && uint32_t(child + 0xA0u - (sp - 19)) > 14 &&
                !X86_EMEM32(X86_EP(child, 0xA0))) {
                // Short unlinked path. Keep the three pushes, even for a rejected material.
                ctx.last_icall = t;
                X86_MEM32(sp - 8) = bp;
                X86_MEM32(sp - 12) = child;
                X86_MEM32(sp - 16) = ctx.edi;
                accepted = (X86_EMEM32(X86_EP(child, 0x98)) & 512) != 0;
            } else {
                ctx.eax = ctx.ecx = child;
                ctx.edx = table;
                ctx.esi = i;
                ctx.ebp = bp;
                ctx.esp = sp - 4;
                if (Overlay && t == 0x1C539Bu) {
                    ctx.last_icall = t;
                    CheckMeshSlots<false>(ctx, base);
                } else {
                    static uint64_t site;
                    x86_icall_site(ctx, base, t, &site);
                }
                accepted = ctx.eax != 0;
                object = ctx.ecx;
                table = ctx.edx;
                i = ctx.esi;
                bp = ctx.ebp;
                sp = ctx.esp;
            }
            if (!accepted) break;
        }
        ++i;
        X86_BARRIER();
    } while (i < count);
    ctx.eax = accepted;
    ctx.ecx = object;
    ctx.edx = table;
    ctx.esi = X86_MEM32(sp);
    ctx.esp = bp + 8;
    ctx.ebp = X86_MEM32(bp);
}

// The two wrappers at 001C53EE and 001C5809 differ in their return
// addresses and renderer method. Both forward a failed check to +CC.
template <bool Overlay>
static inline void SubmitMeshMaterial(X86Context& ctx, uint8_t* base) {
    ctx.esp -= 4;
    X86_MEM32(ctx.esp) = ctx.esi;
    ctx.esi = ctx.ecx;
    ctx.eax = X86_MEM32(ctx.ecx);
    uint32_t check = X86_EMEM32(X86_EP(ctx.eax, 0x78));
    ctx.esp -= 4;
    X86_MEM32(ctx.esp) = Overlay ? 0x1C5811u : 0x1C53F6u;
    if (check == (Overlay ? 0x1C62C9u : 0x1C539Bu)) {
        ctx.last_icall = check;
        CheckMeshSlots<Overlay>(ctx, base);
    } else {
        static uint64_t site;
        x86_icall_site(ctx, base, check, &site);
    }
    bool valid = ctx.eax != 0;
    ctx.ecx = X86_EMEM32(X86_EP(ctx.esp, 8));
    ctx.eax = X86_MEM32(ctx.ecx);
    if (valid) {
        uint32_t section = X86_EMEM32(X86_EP(ctx.esp, 12));
        X86_MEM32(ctx.esp - 4) = section;
        X86_MEM32(ctx.esp - 8) = ctx.esi;
    } else {
        X86_MEM32(ctx.esp - 4) = 0;
        X86_MEM32(ctx.esp - 8) = X86_EMEM32(X86_EP(ctx.esp - 4, 16));
    }
    uint32_t method = valid ? (Overlay ? 0x9C : 0xA8) : 0xCC;
    uint32_t target = X86_EMEM32(X86_EP(ctx.eax, method));
    ctx.esp -= 12;
    X86_MEM32(ctx.esp) = valid ? (Overlay ? 0x1C5826u : 0x1C540Bu) : (Overlay ? 0x1C5834u : 0x1C5419u);
    static uint64_t sites[2];
    x86_icall_site(ctx, base, target, &sites[valid]);
    ctx.esi = X86_MEM32(ctx.esp);
    ctx.esp += 16;
}

static inline void DispatchMesh(X86Context& ctx, uint8_t* base, uint32_t t, uint64_t* site) {
    if (t == 0x1C53EEu || t == 0x1C5809u) {
        ctx.last_icall = t;
        if (t == 0x1C53EEu) SubmitMeshMaterial<false>(ctx, base);
        else SubmitMeshMaterial<true>(ctx, base);
    } else {
        x86_icall_site(ctx, base, t, site);
    }
}
