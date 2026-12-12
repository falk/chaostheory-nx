// Build with the same runtime headers as nv2a_glsl.cpp. Pass a path to
// save the representative fragment shader for a separate UAM compile.
#include "nv2a_glsl.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <string>

namespace {
using gpu::PixelKey;
using gpu::dk::PixelGlsl;

bool keeps_sign(const PixelKey& k, const char* var = "abc") {
    std::string source = PixelGlsl(k, false);
    auto i = source.find(std::string(" ") + var + " = ");
    assert(i != std::string::npos);
    auto expr = source.substr(source.find(" = ", i) + 3);
    assert(expr.starts_with("clamp(") || expr.starts_with("sat("));
    return expr.starts_with("clamp(");
}

PixelKey light() {
    PixelKey k{};
    k.programmable = 1;
    k.count = 0x11104;
    k.tex_modes = 0x18401;
    k.tex[0].kind = k.tex[2].kind = gpu::kTex2D;
    k.tex[3].kind = gpu::kTexCube;
    k.rgb_in[0] = 0xC1C40000;
    k.rgb_out[0] = 0xC0;
    k.rgb_in[1] = 0x4A4B0000;
    k.rgb_out[1] = 0x20D0;
    k.rgb_in[2] = 0x0DC420CC;
    k.rgb_out[2] = 0xD00;
    k.rgb_in[3] = 0x0DC80000;
    k.rgb_out[3] = 0x100C0;
    k.a_in[3] = 0xD4D81010;
    k.a_out[3] = 0xC0;
    k.final_abcd = 0xC;
    k.final_efg = 0x1C80;
    return k;
}

void check_projection() {
    using namespace gpu::dk;
    constexpr uint32_t mov = 1u << 21;
    for (unsigned stage = 0; stage < 4; ++stage) {
        unsigned dst = (9 + stage) << 3;
        // XY only, W written, W written by the ILU, constant destination.
        assert(UnitTextureW({0, mov, 0, dst | 0xC801}) == 15);
        assert(UnitTextureW({0, mov, 0, dst | 0x1801}) == (15 ^ (1u << stage)));
        assert(UnitTextureW({0, 1u << 25, 0, dst | 0x1805}) == (15 ^ (1u << stage)));
        assert(UnitTextureW({0, mov, 0, dst | 0x1001}) == 15);
        assert(UnitTextureW({0, mov, 0, dst | 0xC801, 0, mov, 0, dst | 0x1801}) == 15);
    }

    auto k = light();
    SpecializeTexture(k, 0, true, false, false);
    auto code = PixelGlsl(k, false);
    assert(code.find("tc0.xy / tc0.w") == std::string::npos);
    assert(code.find("tc2.xy / tc2.w") != std::string::npos);
    k = light();
    k.tex[0].shadow = 1;
    k.tex[2].flags = gpu::kTexWide;
    for (unsigned i = 0; i < 4; ++i) SpecializeTexture(k, i, true, true, true);
    assert(!k.tex[0].flags && !k.tex[1].flags && k.tex[2].flags == (gpu::kTexWide | kTexUnitW));
    assert(k.tex[3].flags == kTexUnorm);
    k = light();
    k.programmable = 0;
    SpecializeTexture(k, 0, true, true, true);
    assert(!k.tex[0].flags);
    k = light();
    k.quad = 1;
    SpecializeTexture(k, 0, true, true, true);
    assert(!k.tex[0].flags);
    k = light();
    k.tex[0].rect = 1;
    k.tex[2].flags = kTexPart;
    SpecializeTexture(k, 0, true, true, false);
    SpecializeTexture(k, 2, true, true, false);
    assert(k.tex[0].flags == kTexUnitW && k.tex[2].flags == (kTexUnitW | kTexPart));
    k = light();
    k.tex_modes = 4;
    SpecializeTexture(k, 0, true, true, true);
    assert(!k.tex[0].flags);
    // Wide tap counts can set both high bits. They never imply an
    // ordinary normalized fetch or remove offsets into render targets.
    k = light();
    k.tex[2].flags = gpu::kTexWide | kTexTaps | (3 << kTexTapsShift);
    code = PixelGlsl(k, false);
    assert(code.find("max(t2.rgb") != std::string::npos);
    assert(code.find("bumplum[2].zw") != std::string::npos);
    k.tex[2].rect = 1;
    k.tex[2].flags |= kTexPart;
    assert(PixelGlsl(k, false).find("tc2.xy / tc2.w") != std::string::npos);
    auto wide = k.tex[2].flags;
    SpecializeTexture(k, 2, true, true, true);
    assert(k.tex[2].flags == (wide | kTexUnitW));
    code = PixelGlsl(k, false);
    assert(code.find("tc2.xy / tc2.w") == std::string::npos);
    assert(code.find("wuv2 = min((tc2.xy) / texsize[2].xy * bumplum[2].zw + texsize[2].zw") != std::string::npos);
    assert(code.find("spreadtap4(tex2, wuv2") != std::string::npos);

    // A signed write to T2 replaces the normalized fetch. Preserve it for
    // the final combiner and clamp its unsigned read in the second stage.
    k = light();
    SpecializeTexture(k, 2, true, true, true);
    k.rgb_out[0] = 0xA0;
    k.final_abcd = 0xCA;
    code = PixelGlsl(k, false);
    assert(keeps_sign(k));
    assert(code.find("max(t2.rgb") != std::string::npos);
    assert(code.find("outc.rgb = t2.rgb") != std::string::npos);
}
}  // namespace

int main(int argc, char** argv) {
    check_projection();
    // Include interpolated values outside [0,1]. Check the result of
    // the later sum, since the two products alone can differ in sign.
    auto sat = [](float x) { return std::clamp(x, 0.f, 1.f); };
    for (int byte = 0; byte <= 255; ++byte) {
        for (float v : {-2.f, -1.f, -0.001f, 0.f, 0.001f, 0.5f, 1.f, 2.f}) {
            float p = (byte / 255.f) * v;
            for (float d : {0.f, 0.2f, 0.5f, 1.f}) {
                float original = std::clamp(p, -1.f, 1.f);
                assert(sat(d * v + original) == sat(d * v + sat(p)));
                assert(sat(std::fma(d, v, original)) == sat(std::fma(d, v, sat(p))));
            }
        }
    }
    // Both halves of a stage read the old register values. A signed read in
    // the same stage must not make its own result live as a signed value.
    PixelKey k{};
    k.programmable = 1;
    k.count = 2;
    k.rgb_in[0] = 0xCC000000;
    k.rgb_out[0] = 0xC0;
    k.final_abcd = 0xC;
    for (unsigned mod = 0; mod < 256; mod += 32) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            k.rgb_in[1] = (mod | 12u) << shift;
            assert(keeps_sign(k) == (mod >= 0xC0));
            k.rgb_in[1] = 0;
            k.a_in[1] = (mod | 12u) << shift;
            assert(keeps_sign(k) == (mod >= 0xC0));
            k.a_in[1] = 0;
        }
    }

    k.final_abcd = 0;  // implicit R0 fog blend
    assert(keeps_sign(k));
    k.final_abcd = 0xE;  // V1R0_SUM sees both original operands
    assert(keeps_sign(k));
    k.rgb_out[0] = 0x50;
    assert(keeps_sign(k));
    k.rgb_out[0] = 0xC0;
    k.final_abcd = 0xC;
    k.final_efg = 0xCC000000;
    assert(keeps_sign(k));
    k.final_efg = 0x0000FC00;
    assert(keeps_sign(k));
    k.final_efg = 0x000000C0;  // flags
    assert(!keeps_sign(k));
    k.a_out[1] = 0x4000;
    assert(keeps_sign(k));
    k.a_out[1] = 0;
    k.rgb_out[0] = 0x800C0;  // blue to alpha
    k.a_in[1] = 0xDC000000;
    assert(keeps_sign(k));
    k.a_in[1] = 0;
    k.rgb_out[0] = 0xC;
    assert(!keeps_sign(k, "cdc"));
    k.rgb_out[0] = 0xC00;
    assert(!keeps_sign(k, "msc"));
    k.rgb_out[0] = 0;
    k.a_out[0] = 0xC0;
    assert(!keeps_sign(k, "aba"));
    k.rgb_out[1] = 0x4000;
    assert(keeps_sign(k, "aba"));

    auto demo = light();
    assert(!keeps_sign(demo));
    auto other = demo;
    other.a_in[3] = 0xCC000000;  // simultaneous alpha read of R0.b
    assert(keeps_sign(other));
    other = demo;
    other.a_in[1] = 0x0E;  // V1R0_SUM also consumes R0.b
    assert(keeps_sign(other));
    other = demo;
    other.rgb_out[3] = 0x100D0;  // original R0 survives
    assert(keeps_sign(other));
    other = demo;
    other.rgb_in[2] = 0x0DE420CC;  // negated V0 changes the sign argument
    assert(keeps_sign(other));
    other = demo;
    other.final_abcd = 0xCD;  // signed R1 reaches the final combiner
    assert(keeps_sign(other));
    assert(!keeps_sign(demo, "msc"));
    // R1 comes from a saturated dot product and then a saturated sum.
    auto source = PixelGlsl(demo, false);
    assert(source.find("max(r1.rgb") == std::string::npos);
    assert(source.find("max(r0.rgb") == std::string::npos);
    // An RGB write alone does not set the range of the alpha channel.
    PixelKey rgb = light();
    rgb.count = 1;
    rgb.rgb_out[0] = 0x80;
    rgb.final_abcd = 8;
    rgb.final_efg = 0x1800;
    assert(PixelGlsl(rgb, false).find("outc.a = max(t0.a") != std::string::npos);
    rgb.rgb_out[0] |= 0x80000;
    assert(PixelGlsl(rgb, false).find("outc.a = t0.a") != std::string::npos);
    for (unsigned i = 0; i < 4; ++i) gpu::dk::SpecializeTexture(demo, i, true, true, true);
    source = PixelGlsl(demo, false);
    assert(source.find("max(t2.rgb") == std::string::npos);
    assert(source.find("max(t3.rgb") == std::string::npos);
    assert(source.find("bumplum[2].zw") == std::string::npos);
    if (argc == 2) {
        std::ofstream out(argv[1]);
        out << PixelGlsl(demo, false);
        assert(out.good());
    }
}
