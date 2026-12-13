// Host microbenchmark only. Use the register footprint of the traced
// Lighthouse light shader, with synthetic mutations and no GPU submission.
#include "constant_runs.h"
#include "nv2a_glsl.h"
#include <array>
#include <chrono>
#include <cstdio>

using namespace gpu::dk;

template<bool filtered>
void run(const char* label, uint64_t mask) {
    using Clock = std::chrono::steady_clock;
    constexpr unsigned draws = 300000;
    std::array<uint32_t, 192 * 4> vc{}, prev{};
    gpu::DrawConstants dc{}, last{};
    unsigned bytes = 0, calls = 0;
    auto start = Clock::now();
    for (unsigned i = 0; i < draws; ++i) {
        vc[4 * (116 + i % 4)] = i;
        vc[4 * (132 + i % 60)] = i;
        dc.surf[0] = float(i);
        auto copy = [&](void* dest, const void* src, unsigned off, unsigned n) {
            bytes += n;
            ++calls;
            std::memcpy(static_cast<uint8_t*>(dest) + off, static_cast<const uint8_t*>(src) + off, n);
        };
        auto vertex = [&](unsigned off, unsigned n) { copy(prev.data(), vc.data(), off, n); };
        if (filtered) ChangedVertexRuns(prev.data(), vc.data(), mask, i != 0, vertex);
        else ChangedConstantRuns(prev.data(), vc.data(), sizeof(vc), i != 0, vertex);
        ChangedConstantRuns(&last, &dc, filtered && i ? offsetof(gpu::DrawConstants, wv) : sizeof(dc),
                            i != 0, [&](unsigned off, unsigned n) { copy(&last, &dc, off, n); });
    }
    double ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count() / draws;
    std::printf("%s %.2f ns/draw, %u bytes, %u runs\n", label, ns, bytes, calls);
}

int main() {
    uint64_t light = 0;
    for (unsigned r : {58,59,96,97,100,101,104,105,106,107,108,109,116,117,118,119,120,121,122})
        light |= 1ull << (r / kVertexBlockRegs);
    for (int i = 0; i < 7; ++i) {
        run<false>("baseline", 0);
        run<true>("light", light);
        run<true>("relative", kAllVertexBlocks);
    }
}
