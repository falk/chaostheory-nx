#include "profile_chains.h"
#include "profile_symbols.h"
#include <cassert>
#include <cstring>

int main(int argc, char** argv) {
    using namespace ct::profile;
    std::vector<Sym> syms;
    std::vector<char> names;
    FILE* f = std::fopen(argv[1], "rb");
    assert(f);
    assert(!ReadSymbols(f, 0, syms, names));
    std::rewind(f);
    bool ok = ReadSymbols(f, 0x120, syms, names);
    std::fclose(f);
    if (argc == 3) {
        assert(!ok);
        return 0;
    }
    assert(ok && syms.size() == 2 && syms[0].start == 0x100 && syms[1].start == 0x120);
    assert(!std::strcmp(names.data() + syms[0].name_offset, "sub_12345678"));
    assert(!std::strcmp(names.data() + syms[1].name_offset, "ct_prof_anchor"));
    Chains c;
    uint32_t path[258];
    for (unsigned i = 0; i < 258; ++i) path[i] = UINT32_MAX - 257 + i;
    c.Add(path, 258);
    c.Add(path, 258);
    c.Add(path + 1, 257);
    c.Write([](unsigned seq, const char* data) { std::printf("profchains: D %u %s.\n", seq, data); });
}
