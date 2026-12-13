// Compare the register mask against the generated GLSL, then simulate
// changing shaders over one persistent GPU buffer.
#include "nv2a_glsl.h"
#include "constant_runs.h"
#include <array>
#include <cassert>
#include <random>

using namespace gpu::dk;

int main() {
    std::mt19937 rng(114);
    for (unsigned op = 0; op < 128; ++op) {
        for (unsigned mux = 0; mux < 64; ++mux) {
            unsigned reg = rng() % 192;
            std::vector<uint32_t> prog{0, op << 21 | reg << 13,
                (mux & 3) << 26 | ((mux >> 2) & 3) << 11, (mux >> 4) << 28 | 1};
            for (unsigned relative : {0u, 2u}) {
                prog[3] |= relative;
                auto src = VertexProgramGlsl(prog, 0xffff, 0, false);
                auto mask = VertexConstantBlocks(prog);
                if (src.find("(c[clamp(") != std::string::npos) assert(mask == kAllVertexBlocks);
                if (src.find("(c[" + std::to_string(reg) + "]") != std::string::npos)
                    assert(mask & (1ull << (reg / kVertexBlockRegs)));
            }
        }
    }
    assert(VertexConstantBlocks({0, 1u << 21, 0, 1, 0, 1u << 21, 0, 3}) == 1);
    assert(VertexConstantBlocks({0, 1u << 21 | 192u << 13, 0, 1}) == kAllVertexBlocks);
    std::array<uint32_t, 192 * 4> gpu{}, state{};
    for (unsigned draw = 0; draw < 20000; ++draw) {
        for (int j = 0; j < 20; ++j) state[rng() % state.size()] = rng();
        uint64_t random = (uint64_t(rng()) << 32) | rng();
        uint64_t mask = draw % 11 == 0 ? 0 : draw % 7 == 0 ? kAllVertexBlocks : random & kAllVertexBlocks;
        ChangedVertexRuns(gpu.data(), state.data(), mask, draw != 0, [&](unsigned off, unsigned n) {
            assert(off % 16 == 0 && n && n % 16 == 0 && n <= 1024 && off + n <= sizeof(gpu));
            std::memcpy(gpu.data() + off / 4, state.data() + off / 4, n);
        });
        for (unsigned j = 0; j < state.size(); ++j)
            if (!draw || (mask & (1ull << (j / (4 * kVertexBlockRegs))))) assert(gpu[j] == state[j]);
    }
}
