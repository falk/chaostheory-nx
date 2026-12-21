// Included after the translated reference functions by test_mesh_submit.py.
static void dispatch(X86Context& ctx, uint8_t* base, uint32_t t) {
    ctx.last_icall = t;
    switch (t) {
        case 0x11EFB6: return sub_0011EFB6(ctx, base);
        case 0x1837AA: return sub_001837AA(ctx, base);
        case 0x1C541D: return sub_001C541D(ctx, base);
        case 0x23B58B: return sub_0023B58B(ctx, base);
        case 0x1C53EE: return sub_001C53EE(ctx, base);
        case 0x1C5809: return sub_001C5809(ctx, base);
        case 0x1C539B: return sub_001C539B(ctx, base);
        case 0x1C62C9: return sub_001C62C9(ctx, base);
        case 0x17A9E6:
            if (!X86_MEM32(ctx.ecx + 160)) return sub_0017A9E6(ctx, base);
            break;
    }
    // Preserve the renderer's input context in guest memory for comparison.
    if (t >= 0x300000) {
        memcpy(base + 5120, &ctx, sizeof ctx);
        ctx.esp += 8;
    } else if (t == 0x200001 && ctx.esi < 5) {
        X86_MEM32(ctx.ebp - 24 + 4 * (ctx.esi + 1)) = 0;
    }
    ctx.eax = t & 3;
    ctx.esp += 4;
    ctx.edx ^= t;
    ctx.ecx += 7;
    ctx.xmm[0].u[1] += 3;
    base[3]++;
}

static int check() {
    std::mt19937 rng(720);
    uint8_t ref[8192]{}, alt[8192]{};
    for (unsigned n = 0; n < 100000; ++n) {
        X86Context c{}, d{};
        for (auto& x : c.xmm) for (auto& lane : x.u) lane = rng();
        c.eax = rng(); c.ecx = rng(); c.edx = rng(); c.ebx = rng();
        c.esp = 8000 + n % 4; c.ebp = 7168; c.esi = 512; c.edi = 1024;
        c.last_icall = rng();
        auto base = ref;
        for (int i = 7850; i < 8004; ++i) ref[i] = rng();
        X86_MEM32(512) = 1536;
        X86_MEM32(1024) = 2048;
        X86_MEM32(512+0x50) = rng()%4 ? 0 : 11;
        X86_MEM32(512+0x54) = rng()%3;
        X86_MEM32(512+0x4C) = rng()%3;
        X86_MEM8(c.ebp+0x6F) = rng()%9 == 0;
        for (unsigned slot : {0x98, 0x9C, 0xA4, 0xAC})
            X86_MEM32(2048+slot) = rng()%4 ? (rng()%2 ? 0x1C541D : 0x23B58B) : 0x210000 + rng()%3;
        for (unsigned slot : {0x9C, 0xA8, 0xCC}) X86_MEM32(1536+slot) = 0x300000+slot;
        const bool overlay = rng()%2;
        X86_MEM32(2048+128) = rng()%9 ? (overlay ? 0x1C5809 : 0x1C53EE) : 0x300123;
        X86_MEM32(2048+120) = rng()%9 ? (overlay ? 0x1C62C9 : 0x1C539B) : 0x211001;
        X86_MEM32(2560) = 2816;
        X86_MEM32(2816+120) = 0x1C539B;
        constexpr unsigned offsets[] = {72,80,88,100,104,96};
        if (overlay) X86_MEM32(1024+72) = rng()%7 ? 2560 : 0;
        for (unsigned j = 0; j < 6; ++j) {
            unsigned child = 3072 + j*256, table = 5632 + j*192;
            X86_MEM32((overlay ? 2560 : 1024)+offsets[j]) = rng()%3 ? child : 0;
            X86_MEM32(child) = table;
            X86_MEM32(table+120) = rng()%4 ? 0x17A9E6 : 0x200000 + rng()%2;
            X86_MEM32(child+152) = rng();
            X86_MEM32(child+160) = rng()%5 ? 0 : 1;
        }
        memcpy(alt,ref,sizeof ref);
        memcpy(&d,&c,sizeof c);
        if (original(c,ref) != native(d,alt)) return 1;
        if (memcmp(&c,&d,sizeof c)) return 2;
        if (memcmp(ref,alt,sizeof ref)) return 3;
    }
    for (unsigned j = 0; j < callCount; ++j) {
        for (unsigned n = 0; n < 3000; ++n) {
            X86Context c{}, d{};
            for (auto& x : c.xmm) for (auto& lane : x.u) lane = rng();
            c.eax = 128 + n % 4;
            c.edx = 1024 + n % 4;
            c.ecx = 2048;
            c.esi = rng(); c.edi = rng(); c.ebp = rng(); c.ebx = rng(); c.last_icall = rng();
            c.esp = 8000 + n % 4;
            auto base = ref;
            X86_MEM32(c.esp) = rng() % 9 - 1;
            X86_MEM32(c.ecx + 0x1B0) = 4096;
            X86_MEM32(c.ecx + 0x1B4) = 4;
            memcpy(alt,ref,sizeof ref);
            memcpy(&d,&c,sizeof c);
            leaf(false,j,n%3,c,ref);
            leaf(true,j,n%3,d,alt);
            if (memcmp(&c,&d,sizeof c) || memcmp(ref,alt,sizeof ref)) return 4+j;
        }
    }
    return 0;
}
#ifdef ARM_TEST
extern "C" void _start() {
    int rc = check();
    asm volatile("mov w0,%w0; mov x8,93; svc 0"::"r"(rc):"x0","x8");
    __builtin_unreachable();
}
#else
int main() { return check(); }
#endif
