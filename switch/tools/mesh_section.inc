    // 0019DE4A to 0019DED5. A constant predicate changes only AL, the
    // last target and the guest return word. Keep all other registers live.
    {
        auto predicate = [&](uint32_t slot, uint32_t ret, uint64_t* site) __attribute__((always_inline)) {
            x86_eax = X86_MEM32(x86_edi);
            x86_ecx = x86_edi;
            uint32_t t = X86_EMEM32(X86_EP(x86_eax, slot));
            X86_PUSHL(ret);
            if (t == 0x1C541Du || t == 0x23B58Bu) {
                ctx.last_icall = t;
                x86_eax = (x86_eax & 0xFFFFFF00u) | uint32_t(t == 0x23B58Bu);
                x86_esp += 4;
            } else {
                // INSERT_PREDICATE_DISPATCH
            }
            return uint8_t(x86_eax);
        };
        auto matches = [&](uint32_t pass, uint32_t slot, uint32_t ret, uint64_t* site) __attribute__((always_inline)) {
            X86_EMEM32(X86_EP(x86_ebp, 0x4C)) = X86_EMEM32(X86_EP(x86_esi, 0x4C));
            x86_eax = predicate(slot, ret, site);
            x86_ecx = X86_EMEM32(X86_EP(x86_ebp, 0x4C)) == pass;
            return x86_eax == x86_ecx;
        };
        bool special = X86_EMEM32(X86_EP(x86_esi, 0x50)) == 11;
        if (!special && !matches(2, 0x98, 0x19DE60, &x86_icache[36]) &&
            !matches(1, 0x9C, 0x19DE80, &x86_icache[37])) {
            if (X86_EMEM32(X86_EP(x86_esi, 0x50)) != 11) goto loc_0019DF3E;
            special = true;
        }
        if (special && !predicate(0xA4, 0x19DEA4, &x86_icache[38])) goto loc_0019DF3E;
        if (!predicate(0xAC, 0x19DEB6, &x86_icache[39]) &&
            X86_EMEM32(X86_EP(x86_esi, 0x54))) goto loc_0019DF3E;
        if (X86_EMEM8(X86_EP(x86_ebp, 0x6F))) goto loc_0019DF3E;
        x86_eax = X86_MEM32(x86_edi);
        X86_PUSHL(x86_ebp - 4);
        X86_PUSHL(x86_esi);
        x86_ecx = x86_edi;
        // INSERT_SECTION_DISPATCH
    }
