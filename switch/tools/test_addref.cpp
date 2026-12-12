#include "d3d/resource_refs.h"
#include <random>

namespace {
alignas(16) uint8_t reference[512], candidate[512];
uint8_t* g_base = reference;
void W32(uint32_t addr, uint32_t v) { memcpy(g_base + addr, &v, 4); }
#include "reference.inc"
}

int main() {
    std::mt19937 rng(720);
    for (unsigned i = 0; i < 100000; ++i) {
        X86Context a{}, b{};
        for (size_t j = 0; j + 4 <= sizeof a; j += 4) {
            uint32_t word = rng();
            memcpy(reinterpret_cast<uint8_t*>(&a) + j, &word, 4);
        }
        for (auto& c : reference) c = uint8_t(rng());
        a.esp = 256 + i % 4;
        // Include both argument slots, unaligned addresses, and parents
        // overlapping the header or the emulated stack.
        uint32_t resource = i % 7 == 0 ? a.esp - 4 : i % 7 == 1 ? a.esp - 8 : 64 + i % 4;
        uint32_t common = rng();
        if (i % 3 == 0) common = (common & ~0x7f0000u) | 0x50000u;
        W32(resource, common);
        const uint32_t parents[] = {0, resource, resource + 1, 384, a.esp - 4, a.esp - 8, resource + 20};
        W32(resource + 20, parents[(i / 7) % 7]);
        memcpy(&b, &a, sizeof a);
        memcpy(candidate, reference, sizeof reference);
        CallGuest(a, 0x425080, &resource, 1);
        d3d::AddRefSC3(b, candidate, resource);
        if (memcmp(&a, &b, sizeof a)) return 2;
        if (memcmp(reference, candidate, sizeof reference)) return 3;
    }
    return 0;
}
