#pragma once
// GLSL 4.60 for the title's shaders and fixed function state, for UAM (deko3d). The same translation as the SDK's HLSL
// generator (runtime/gpu/shaders.cpp), from the same keys, read the same way.
//
// Interface both stages share:
//   uniform block binding 0: vec4 c[192], the vertex constants in hardware order (D3D register + 96), vertex stage
//   uniform block binding 1: gpu::DrawConstants, std140 (it holds only vec4 arrays and 4x4 matrices)
//   vertex input vN: attribute location N
//   varyings: d0 0, d1 1, b0 2, b1 3, tc0..tc3 4..7, fog amount 8, quad stretch 9 (read by QuadGeometryGlsl's
//   geometry shader, or by the pixel shader of a quad drawn as lines)
//   fragment textures 0..3: stage 0..3 (sampler2D, sampler3D, samplerCube or sampler2DShadow by TexInfo)
//   fragment output: location 0
#include <cstdint>
#include <string>
#include <vector>

#include "gpu/shaders.h"

namespace gpu::dk {

// raised with every change to the GLSL these functions write: compiled shaders are cached per version
constexpr uint32_t kGeneratorVersion = 10;

// a decode of the backend's own beside gpu::VertexDecode's: a B8G8R8A8 element read as R8G8B8A8, swizzled in the shader.
// Ryujinx drops the attribute's BGRA bit (VertexAttribState.UnpackFormat masks it out), the console's GPU keeps it
constexpr uint32_t kDecodeBgra = 8;

// TexInfo flag (bit 0, a backend's own): a target drawn in part this frame (dynamic resolution), reads clamped to it
constexpr uint8_t kTexPart = 1;
// TexInfo flag (bit 1, the backend's): a kTexWide stage reading the image, sampler and tap step stage 0 reads (kTexWide,
// projected 2D) at coordinates that may match: where they do (within a fiftieth of a tap step) it takes stage 0's
// result instead of fetching the same taps again (CT_GLOW_FAST=2). Chaos Theory's glow shrink offsets its four stages
// by a fraction of a texel of the scene, which addresses its linear texture in texels: on the console they all sample
// one point, here each would cost a whole box of taps
constexpr uint8_t kTexShare = 2;
// TexInfo flags (bits 3 and 5 to 7, beside the SDK's kTexWide = 4): a kTexWide stage's taps per axis known when the
// shader is made, n - 1 in bits 5 to 7, so its n x n fetches are written out one by one rather than looped over a count
// read from the constants: the GPU then has them all in flight at once (CT_GLOW_FAST=1)
constexpr uint8_t kTexTaps = 8;
constexpr int kTexTapsShift = 5;
// Vertex program leaves oTn.w at its default 1, so a projected 2D
// lookup doesn't need to interpolate W and divide by it per fragment.
constexpr uint8_t kTexUnitW = 16;
static_assert((kTexUnitW & (kTexPart | kTexShare | kTexWide | kTexTaps | (7 << kTexTapsShift))) == 0);
// Only wide filters use bits 5..7 for the tap count. For ordinary samples,
// record identity UV placement and a normalized fetch independently.
constexpr uint8_t kTexIdentityUV = 1 << 5;
constexpr uint8_t kTexUnorm = 1 << 6;
inline bool PlainTextureFlag(const TexInfo& t, uint8_t flag) {
    return !(t.flags & kTexWide) && (t.flags & flag);
}
static_assert(((kTexPart | kTexShare | kTexTaps | (7 << kTexTapsShift)) & kTexWide) == 0, "the SDK's flag stays apart");

// CT_RCP_CLAMP: vertex shader reciprocals clamped (read at start, changed by the debug menu between frames)
extern bool g_rcp_clamp;

// a vertex program, regs the v registers the draw supplies, decode per register as gpu::Assembled::decode
// One bit per group of kVertexBlockRegs. Relative addressing can reach any block.
uint64_t VertexConstantBlocks(const std::vector<uint32_t>& program);
uint8_t UnitTextureW(const std::vector<uint32_t>& program);
void SpecializeTexture(PixelKey& key, unsigned stage, bool unit_w, bool identity_uv, bool unorm);
std::string VertexProgramGlsl(const std::vector<uint32_t>& program, uint16_t regs, uint64_t decode, bool quad);
std::string FixedVertexGlsl(uint16_t regs, bool pretransformed, uint64_t decode, const FixedKey& f, bool quad);
// the geometry shader of full screen passes drawn as triangles: the stretch taken back out once a triangle
const char* QuadGeometryGlsl();
// alpha_test false: the draw has the alpha test off, so the shader leaves out its discard (and keeps early depth)
std::string PixelGlsl(const PixelKey& k, bool alpha_test = true);

}  // namespace gpu::dk
