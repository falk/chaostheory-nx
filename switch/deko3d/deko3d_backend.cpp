// The title's Direct3D 8 calls drawn with deko3d on the Switch's Maxwell GPU. The same console path as the SDK's
// D3D12 backend (runtime/gpu/d3d12.cpp): guest surfaces become render targets at the console size, guest textures are
// decoded on the CPU and uploaded, the shaders are the SDK's translation as GLSL (nv2a_glsl.cpp) compiled by UAM.
//
// Frames: kFrames frames in flight. Each frame slot owns its command memory, its upload ring and the resources freed
// while it recorded; all of it is reused once the slot's fence (signalled after its present) has passed.
// Hazards: images carry the epoch of their last render, copy write and read; a write after a read or a read after a
// write in the same epoch takes a full barrier with image and L2 invalidation, which starts a new epoch.
// Descriptors: one image descriptor per image for its life, samplers cached by state; both tables written by the CPU,
// slots never reused before every frame that used them is done, new ones made visible by a descriptor invalidate.
#include <switch.h>
#include <deko3d.h>
#include <arm_acle.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/app.h"
#include "common/perf_stats.h"
#include "core/log.h"
#include "d3d/gpu_frame.h"
#include "d3d/occlusion.h"
#include "gpu/backend.h"
#include "gpu/shaders.h"
#include "gpu/texture.h"
#include "gpu/vertex.h"
#include "harness.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "nv2a_glsl.h"
#include "shader_cache.h"
#include "draw_cache.h"
#include "constant_runs.h"
#include "cpu_interval.h"
#include "debug_menu.h"

// every memory block made (dkMemBlockCreate wrapped at link time, -Wl,--wrap; deko3d itself never calls it), for
// the clean exit's ShutdownForExit: the backend keeps its blocks for good, and the device's destruction leaves them
static std::mutex g_blocks_lock;
static std::vector<DkMemBlock> g_blocks;

extern "C" {
DkMemBlock __real_dkMemBlockCreate(const DkMemBlockMaker* maker);
DkMemBlock __wrap_dkMemBlockCreate(const DkMemBlockMaker* maker) {
    DkMemBlock b = __real_dkMemBlockCreate(maker);
    if (b) {
        std::lock_guard<std::mutex> lock(g_blocks_lock);
        g_blocks.push_back(b);
    }
    return b;
}
}

namespace gpu {

// presents so far, for the pad script's frame-relative presses (switch_input.cpp)
std::atomic<uint64_t> g_presented{0};

namespace {

constexpr uint32_t kFrames = 2;
constexpr uint32_t kRingChunk = 8u << 20;   // upload ring chunk, per frame slot as needed
constexpr uint32_t kCmdChunk = 1u << 20;    // command memory chunk
constexpr uint32_t kImageDescs = 8192;
constexpr uint32_t kSamplerDescs = 1024;
constexpr uint32_t kReportSlots = 4096;     // counter reports in flight: two 16 byte reports per counted draw
constexpr uint64_t kStaleFrames = 8;        // frames a target may go unused and still be read back
constexpr uint32_t kSpanSlots = 16;        // GPU timestamps per frame around each submitted list (start, end pairs)
constexpr uint32_t kMarks = 1024;           // GPU timestamps per frame at render target changes (per pass GPU time)
constexpr uint64_t kShaderMark = 1ull << 63;  // a mark's label bit: a pixel shader's draws in a pass (kShaderFrame)
constexpr uint64_t kShaderFrame = 300;        // CT_PERF_DIAG: one frame in this many timed by pixel shader as well

using Clock = std::chrono::steady_clock;
double Ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

float Bits(uint32_t v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

void Color(uint32_t argb, float* o) {
    o[0] = ((argb >> 16) & 255) / 255.0f;
    o[1] = ((argb >> 8) & 255) / 255.0f;
    o[2] = (argb & 255) / 255.0f;
    o[3] = (argb >> 24) / 255.0f;
}

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

// bytes per row of a 32 bit surface in guest memory, rounded to 64
uint32_t GuestPitch(uint32_t width) { return (width * 4 + 63) & ~63u; }

// Morton order (the console's swizzled textures): x and y bits interleave from the lowest, an axis drops out once
// its size is used up; v's bits spread over mask's
uint32_t Deposit(uint32_t v, uint32_t mask) {
    uint32_t r = 0;
    for (uint32_t bit = 1; mask; bit <<= 1, mask &= mask - 1)
        if (v & bit) r |= mask & (~mask + 1);
    return r;
}

// rows packed BGRA at the target's guest size into guest memory: rows at GuestPitch, or Morton order for a target
// whose surface is a swizzled texture (rendered into, then locked and read by the CPU: the save game thumbnail)
void ToGuest(uint8_t* guest, const uint8_t* px, uint32_t gw, uint32_t gh, bool swizzled) {
    if (!swizzled) {
        uint32_t pitch = GuestPitch(gw);
        for (uint32_t y = 0; y < gh; y++) std::memcpy(guest + size_t(y) * pitch, px + size_t(y) * gw * 4, gw * 4);
        return;
    }
    uint32_t mx = 0, my = 0, bit = 1;
    for (uint32_t i = 0; (1u << i) < gw || (1u << i) < gh; i++) {
        if ((1u << i) < gw) mx |= bit, bit <<= 1;
        if ((1u << i) < gh) my |= bit, bit <<= 1;
    }
    std::vector<uint32_t> dx(gw);
    for (uint32_t x = 0; x < gw; x++) dx[x] = Deposit(x, mx);
    for (uint32_t y = 0; y < gh; y++) {
        const uint32_t oy = Deposit(y, my);
        for (uint32_t x = 0; x < gw; x++) std::memcpy(guest + size_t(dx[x] | oy) * 4, px + (size_t(y) * gw + x) * 4, 4);
    }
}

// --- console enums (GL values) to deko3d ---

DkBlendFactor Blend(uint32_t v, bool alpha) {
    switch (v) {
        case 0: return DkBlendFactor_Zero;
        case 1: return DkBlendFactor_One;
        case 0x300: return alpha ? DkBlendFactor_SrcAlpha : DkBlendFactor_SrcColor;
        case 0x301: return alpha ? DkBlendFactor_InvSrcAlpha : DkBlendFactor_InvSrcColor;
        case 0x302: return DkBlendFactor_SrcAlpha;
        case 0x303: return DkBlendFactor_InvSrcAlpha;
        case 0x304: return DkBlendFactor_DstAlpha;
        case 0x305: return DkBlendFactor_InvDstAlpha;
        case 0x306: return alpha ? DkBlendFactor_DstAlpha : DkBlendFactor_DstColor;
        case 0x307: return alpha ? DkBlendFactor_InvDstAlpha : DkBlendFactor_InvDstColor;
        case 0x308: return DkBlendFactor_SrcAlphaSaturate;
        case 0x8001: return DkBlendFactor_ConstColor;
        case 0x8002: return DkBlendFactor_InvConstColor;
        case 0x8003: return DkBlendFactor_ConstAlpha;
        case 0x8004: return DkBlendFactor_InvConstAlpha;
        default: return DkBlendFactor_One;
    }
}

DkBlendOp BlendOp(uint32_t v) {
    switch (v) {
        case 0x800A: return DkBlendOp_Sub;
        case 0x800B: return DkBlendOp_RevSub;
        case 0x8007: return DkBlendOp_Min;
        case 0x8008: return DkBlendOp_Max;
        default: return DkBlendOp_Add;
    }
}

// D3DCMP_NEVER 0x200 to D3DCMP_ALWAYS 0x207, deko3d's order from 1
DkCompareOp Cmp(uint32_t v) { return DkCompareOp(v >= 0x200 && v <= 0x207 ? v - 0x200 + 1 : 8); }

DkStencilOp StencilOp(uint32_t v) {
    switch (v) {
        case 0: return DkStencilOp_Zero;
        case 0x1E01: return DkStencilOp_Replace;
        case 0x1E02: return DkStencilOp_Incr;
        case 0x1E03: return DkStencilOp_Decr;
        case 0x150A: return DkStencilOp_Invert;
        case 0x8507: return DkStencilOp_IncrWrap;
        case 0x8508: return DkStencilOp_DecrWrap;
        default: return DkStencilOp_Keep;
    }
}

// D3DTADDRESS: 1 wrap, 2 mirror, 3 clamp, 4 border, 5 clamp to edge
DkWrapMode Address(uint32_t v) {
    switch (v) {
        case 2: return DkWrapMode_MirroredRepeat;
        case 3: case 5: return DkWrapMode_ClampToEdge;
        case 4: return DkWrapMode_ClampToBorder;
        default: return DkWrapMode_Repeat;
    }
}

DkImageFormat HostImageFormat(Host h) {
    switch (h) {
        case Host::BC1: return DkImageFormat_RGBA_BC1;
        case Host::BC2: return DkImageFormat_RGBA_BC2;
        case Host::BC3: return DkImageFormat_RGBA_BC3;
        case Host::R32F: return DkImageFormat_R32_Float;
        case Host::R16Unorm: return DkImageFormat_R16_Unorm;
        default: return DkImageFormat_BGRA8_Unorm;
    }
}

// a vertex element's DXGI_FORMAT (as gpu::Assemble names them) as a deko3d attribute
bool VertexFormat(uint8_t dxgi, DkVtxAttribState& a) {
    a.isBgra = 0;
    switch (dxgi) {
        case 2: a.size = DkVtxAttribSize_4x32; a.type = DkVtxAttribType_Float; return true;   // R32G32B32A32_FLOAT
        case 6: a.size = DkVtxAttribSize_3x32; a.type = DkVtxAttribType_Float; return true;   // R32G32B32_FLOAT
        case 16: a.size = DkVtxAttribSize_2x32; a.type = DkVtxAttribType_Float; return true;  // R32G32_FLOAT
        case 41: a.size = DkVtxAttribSize_1x32; a.type = DkVtxAttribType_Float; return true;  // R32_FLOAT
        case 42: a.size = DkVtxAttribSize_1x32; a.type = DkVtxAttribType_Uint; return true;   // R32_UINT
        case 87: a.size = DkVtxAttribSize_4x8; a.type = DkVtxAttribType_Unorm; return true;   // B8G8R8A8, swizzled by dk::kDecodeBgra
        case 28: a.size = DkVtxAttribSize_4x8; a.type = DkVtxAttribType_Unorm; return true;   // R8G8B8A8_UNORM
        case 49: a.size = DkVtxAttribSize_2x8; a.type = DkVtxAttribType_Unorm; return true;   // R8G8_UNORM
        case 61: a.size = DkVtxAttribSize_1x8; a.type = DkVtxAttribType_Unorm; return true;   // R8_UNORM
        case 13: a.size = DkVtxAttribSize_4x16; a.type = DkVtxAttribType_Snorm; return true;  // R16G16B16A16_SNORM
        case 37: a.size = DkVtxAttribSize_2x16; a.type = DkVtxAttribType_Snorm; return true;  // R16G16_SNORM
        case 58: a.size = DkVtxAttribSize_1x16; a.type = DkVtxAttribType_Snorm; return true;  // R16_SNORM
        case 14: a.size = DkVtxAttribSize_4x16; a.type = DkVtxAttribType_Sint; return true;   // R16G16B16A16_SINT
        case 38: a.size = DkVtxAttribSize_2x16; a.type = DkVtxAttribType_Sint; return true;   // R16G16_SINT
        case 59: a.size = DkVtxAttribSize_1x16; a.type = DkVtxAttribType_Sint; return true;   // R16_SINT
        default: return false;
    }
}

// --- memory ---

struct Mem {
    DkMemBlock block = nullptr;
    uint32_t offset = 0, size = 0, chunk = 0;
    uint8_t* cpu = nullptr;
    DkGpuAddr gpu = 0;
    explicit operator bool() const { return block != nullptr; }
};

// free spans over memblocks grown on demand (after deko9's Heap)
class Heap {
public:
    void Init(DkDevice dev, uint32_t flags, uint32_t chunk, uint32_t tail = 0) {
        dev_ = dev, flags_ = flags, chunk_ = chunk, tail_ = tail;
    }
    bool Alloc(uint32_t size, uint32_t align, Mem& out) {
        if (!size) return false;
        align = std::max<uint32_t>(align, 256);
        size = AlignUp(size, 256);
        for (int attempt = 0; attempt < 2; attempt++) {
            for (uint32_t c = 0; c < chunks_.size(); c++) {
                Chunk& ch = chunks_[c];
                for (auto it = ch.free.begin(); it != ch.free.end(); ++it) {
                    uint32_t span = it->first, span_size = it->second, start = AlignUp(span, align);
                    if (uint64_t(start - span) + size > span_size) continue;
                    uint32_t end = span + span_size;
                    ch.free.erase(it);
                    if (start > span) ch.free[span] = start - span;
                    if (start + size < end) ch.free[start + size] = end - (start + size);
                    out.block = ch.block;
                    out.offset = start;
                    out.size = size;
                    out.chunk = c;
                    out.gpu = dkMemBlockGetGpuAddr(ch.block) + start;
                    void* cpu = (flags_ & DkMemBlockFlags_CpuAccessMask) ? dkMemBlockGetCpuAddr(ch.block) : nullptr;
                    out.cpu = cpu ? static_cast<uint8_t*>(cpu) + start : nullptr;
                    return true;
                }
            }
            if (attempt) break;
            uint32_t bytes = AlignUp(std::max(chunk_, size + align + tail_), DK_MEMBLOCK_ALIGNMENT);
            DkMemBlockMaker m;
            dkMemBlockMakerDefaults(&m, dev_, bytes);
            m.flags = flags_;
            DkMemBlock block = dkMemBlockCreate(&m);
            if (!block) {
                LOGE("deko3d: no memblock of %u KiB (flags %X)", bytes >> 10, flags_);
                return false;
            }
            Chunk ch{block, {}};
            ch.free[0] = bytes - tail_;
            chunks_.push_back(std::move(ch));
        }
        return false;
    }
    void Free(const Mem& m) {
        if (!m.block) return;
        auto& free = chunks_[m.chunk].free;
        uint32_t start = m.offset, size = m.size;
        auto next = free.lower_bound(start);
        if (next != free.end() && start + size == next->first) {
            size += next->second;
            next = free.erase(next);
        }
        if (next != free.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second == start) {
                start = prev->first;
                size += prev->second;
                free.erase(prev);
            }
        }
        free[start] = size;
    }

private:
    struct Chunk {
        DkMemBlock block;
        std::map<uint32_t, uint32_t> free;  // offset -> size
    };
    DkDevice dev_ = nullptr;
    uint32_t flags_ = 0, chunk_ = 0, tail_ = 0;
    std::vector<Chunk> chunks_;
};

// --- images ---

// an image with its memory, its descriptor slot and its hazard epochs
struct Img {
    DkImage image;
    DkImageLayout layout;
    Mem mem;
    uint32_t desc = ~0u;
    DkImageFormat fmt = DkImageFormat_None;
    DkImageType type = DkImageType_2D;
    uint32_t w = 0, h = 0, d = 1, levels = 1;
    bool depth = false;
    uint64_t render = 0, copy_write = 0, read = 0;
    // CT_LIGHT_BARRIERS=1: copy engine and 2D engine reads by the full barriers' epoch, 3D renders and samples by the
    // light ones' (each full barrier starts one of those too)
    uint64_t copy_read = 0, render3d = 0, sample3d = 0;
    uint64_t writes = 0;  // renders and copies into it so far
    bool live() const { return mem.block != nullptr; }
};

enum class Access : uint8_t { Sample, Render, CopyRead, CopyWrite };

struct Target {
    Img img;
    bool depth = false;
    uint32_t gw = 0, gh = 0;
    uint32_t data = 0, bytes = 0;
    uint64_t epoch = 0, sig = 0;  // last lock seen, guest memory as last matched
#ifdef XBE_HAS_DIRTY_MARKS
    uint64_t marks = 0;
#endif
    bool drawn = false;           // the GPU wrote it since the last read back
    bool cpu = false;             // a depth target's memory rewritten by the CPU since the GPU last drew it
    int zdir = 0;                 // a depth target: the compare direction last tested over it, 1 less, 2 greater
    uint64_t sig_frame = 0;       // a depth target: the frame its memory was last taken as drawn over
    bool swizzled = false;        // a swizzled texture's memory: read backs go in Morton order (ToGuest)
    uint32_t aw = 0, ah = 0;      // host pixels its picture covers (dynamic resolution), set when drawn
    std::vector<uint8_t> read;    // what Sync left in guest memory
    std::unique_ptr<Img> fb;      // copy read by draws that sample the target they render to
    std::unique_ptr<Img> colour;  // a depth target's bytes as a colour format reads them (DepthAsColour)
    uint64_t colour_of = ~0ull;   // img.writes when colour was converted
    // the frames (+1) of its last two whole clears (colour: RGB, depth: Z), for the async shaders' skips
    uint64_t cleared = 0, cleared_before = 0;
};

struct Tex {
    Img img;
    TextureDesc d;
    uint32_t levels = 1;
    uint64_t sig = 0, frame = 0, palette = 0;
};

// MemSig hashes a surface up to kSigWholeMax bytes whole, a bigger one as evenly spaced samples
constexpr uint32_t kSigWholeMax = 65536;
constexpr uint32_t kSigSamples = 64;
constexpr uint32_t kSigSampleBytes = 64;

// A change check of n bytes: four CRC32C streams over interleaved 8 byte words, the A57 retiring one crc32cx a cycle
// while gpu::Hash's chain of 128 bit multiplies takes several per 16 bytes (it ran over every texture every frame)
uint64_t Sig(const uint8_t* p, size_t n, uint64_t seed) {
    uint32_t a = uint32_t(seed), b = uint32_t(seed >> 32), c = ~a, d = ~b;
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t w[4];
        std::memcpy(w, p + i, 32);
        a = __crc32cd(a, w[0]);
        b = __crc32cd(b, w[1]);
        c = __crc32cd(c, w[2]);
        d = __crc32cd(d, w[3]);
    }
    for (; i < n; i++) a = __crc32cb(a, p[i]);
    a = __crc32cw(a, uint32_t(n));
    return (uint64_t(a ^ c) << 32 | (b ^ d)) ^ (uint64_t(c) << 7) ^ (uint64_t(d) << 39);
}

uint64_t MemSig(uint32_t data, uint32_t total) {
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(data));
    uint64_t sig = 0x9E3779B97F4A7C15ull ^ total;
    if (total <= kSigWholeMax) return Sig(p, total, sig);
    for (uint32_t i = 0; i < kSigSamples; i++) {
        const uint8_t* sample = p + uint64_t(total - kSigSampleBytes) * i / (kSigSamples - 1);
        sig = Sig(sample, kSigSampleBytes, sig);
    }
    return sig;
}

// MemSig samples a big surface and misses small writes: after a Sync every byte is compared
bool Changed(const Target& t) {
    if (t.drawn || t.read.empty()) return false;
    uint32_t row = t.gw * 4, pitch = GuestPitch(t.gw);
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(t.data));
    for (uint32_t y = 0; y < t.gh; y++)
        if (std::memcmp(p + size_t(y) * pitch, &t.read[size_t(y) * row], row)) return true;
    return false;
}

// a lock alone proves nothing, reads lock too: only changed bytes mean the CPU wrote it
bool LatchCpuWrite(Target& t) {
#ifdef XBE_HAS_DIRTY_MARKS
    // Sample before the locked lookup so a concurrent mark forces another check.
    const uint64_t marks = DirtyMarks();
    if (t.marks == marks) return false;
    t.marks = marks;
#endif
    uint64_t e = DirtyEpoch(t.data);
    if (e <= t.epoch) return false;
    t.epoch = e;
    uint64_t sig = MemSig(t.data, t.bytes);
    if (sig == t.sig && !Changed(t)) return false;
    t.sig = sig;
    return true;
}

uint64_t TargetMapKey(uint32_t data, bool depth) { return uint64_t(data) << 1 | (depth ? 1 : 0); }

constexpr uint32_t kFmtD16 = 0x2C;     // D3DFMT_D16
constexpr uint32_t kFmtLinD16 = 0x30;  // D3DFMT_LIN_D16
uint8_t ShadowDepthKind(uint32_t format) { return format == kFmtD16 || format == kFmtLinD16 ? 2 : 1; }

TexKind TextureKind(const TextureDesc& d) {
    if (d.cube) return kTexCube;
    if (d.depth > 1) return kTex3D;
    return kTex2D;
}

// D3DTRANSFORMSTATETYPE indices into s.transforms
constexpr size_t kTsView = 2;
constexpr size_t kTsProjection = 3;
constexpr size_t kTsTexture0 = 16;
constexpr size_t kTsWorld = 256;

void MatMul(const float* x, const float* y, float* o) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            o[r * 4 + c] = x[r * 4] * y[c] + x[r * 4 + 1] * y[4 + c] + x[r * 4 + 2] * y[8 + c] + x[r * 4 + 3] * y[12 + c];
}

// GLSL `v * M` over a column major block reads the transpose of the row major matrix
void Transpose(const float* m, float* o) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) o[c * 4 + r] = m[r * 4 + c];
}

void InverseTranspose3x3(const float* wv, float* n) {
    float det = wv[0] * (wv[5] * wv[10] - wv[6] * wv[9]) - wv[1] * (wv[4] * wv[10] - wv[6] * wv[8]) +
                wv[2] * (wv[4] * wv[9] - wv[5] * wv[8]);
    float id = det != 0 ? 1.0f / det : 0.0f;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            n[r * 4 + c] = (wv[r1 * 4 + c1] * wv[r2 * 4 + c2] - wv[r1 * 4 + c2] * wv[r2 * 4 + c1]) * id;
        }
}

// D3DLIGHT8 as floats: Type, Diffuse[4], Specular[4], Ambient[4], Position[3], Direction[3], Range, Falloff,
// Attenuation0 to 2, Theta, Phi
void LightToView(const std::array<uint32_t, 26>& l, const float* vm, float (&o)[7][4]) {
    float f[26];
    std::memcpy(f, l.data(), sizeof(f));
    for (int j = 0; j < 4; j++) {
        o[0][j] = f[1 + j];
        o[1][j] = f[5 + j];
        o[2][j] = f[9 + j];
    }
    const float* pos = f + 13;
    const float* dir = f + 16;
    for (int j = 0; j < 3; j++) {
        o[3][j] = pos[0] * vm[j] + pos[1] * vm[4 + j] + pos[2] * vm[8 + j] + vm[12 + j];
        o[4][j] = dir[0] * vm[j] + dir[1] * vm[4 + j] + dir[2] * vm[8 + j];
    }
    o[3][3] = f[19];
    o[4][3] = f[20];
    o[5][0] = f[21];
    o[5][1] = f[22];
    o[5][2] = f[23];
    o[6][0] = std::cos(f[24] * 0.5f);
    o[6][1] = std::cos(f[25] * 0.5f);
}

uint32_t Simple(const State& s, uint32_t method) { return s.simple[method >> 2]; }

// a bit per stage whose texture the pixel shader samples: a combiner program's stage in mode none, pass through,
// clip plane, dot_zw or dotproduct fetches nothing (TexFetch, nv2a_glsl.cpp); every stage of the fixed function's
uint32_t SampledStages(const State& s) {
    if (!s.ps) return 0xF;
    uint32_t modes = s.rs[kRsPsTextureModes], sampled = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t m = (modes >> (i * 5)) & 0x1F;
        if (m != 0 && m != 4 && m != 5 && m != 0xA && m != 0x11) sampled |= 1u << i;
    }
    return sampled;
}

// Final glow composite signature from TGP482/BLACK-XBERecomp#39.
bool IsGlowComposite(const State& s, const PixelKey& pk, const TextureDesc& glow, uint32_t prim, uint32_t count,
                     uint32_t rt_w, uint32_t rt_h, uint32_t scene_w, uint32_t scene_h, bool texture_rt) {
    const uint32_t op = Simple(s, kMBlendOp);
    return scene_w && scene_h && prim == 5 && count == 3 && rt_w == scene_w && rt_h == scene_h &&
        !s.rs[kRsZEnable] && pk.programmable && (pk.count & 0xFF) == 1 && pk.tex_modes == 1 && !pk.alphakill &&
        pk.rgb_in[0] == 0xC8C10000 && pk.rgb_out[0] == 0xC0 && pk.final_abcd == 0x00000C00 &&
        pk.final_efg == 0x00001180 && Simple(s, kMBlendEnable) && Simple(s, kMSrcBlend) == 1 &&
        Simple(s, kMDestBlend) == 0x302 && op != 0x800A && op != 0x800B && op != 0x8007 && op != 0x8008 && texture_rt &&
        (Simple(s, kMPsFinalConstant0) >> 24) == 255 && !s.textures[1] && !s.textures[2] && !s.textures[3] &&
        glow.format == 0x12 && uint64_t(glow.width) * 4 == scene_w && uint64_t(glow.height) * 4 == scene_h;
}

void AlignGlow(float* texsize, float fx, float fy, uint32_t scene_w, uint32_t scene_h) {
    // Upstream calibration is in scene pixels. Account for the active part of
    // a cached image when dynamic resolution changes its drawn dimensions.
    texsize[2] += 7.38f / float(scene_w) * fx;
    texsize[3] += 10.77f / float(scene_h) * fy;
}

struct VertexVariant {
    const DkShader* shader = nullptr;
    uint8_t unit_w = 0;
    uint64_t vc_blocks = 0;
};

// the draw's shaders: what they are made from and their cache keys
struct DrawShaders {
    bool prog = false, quad = false, fixed_transform = false;
    uint8_t unit_w = 0;
    uint64_t vc_blocks = 0;
    bool gs = false;  // a quad of triangles: its stretch taken back out by quad_gs_ rather than in the pixel shader
    FixedKey fk;
    uint64_t vkey = 0, pkey = 0;
    const DkShader* vs = nullptr;
    const DkShader* ps = nullptr;
    bool vs_pending = false, ps_pending = false;  // compiling on the shader worker
    const char* keep = nullptr;                   // KeepReason, looked at once a shader is missing (keep_known)
    bool keep_known = false;
    bool blocked = false;                         // a shader of it compiled (or was waited for) on this thread
};

constexpr uint32_t kQuadVertices = 6;
constexpr uint64_t kDeclarationSalt = 0x10000;
constexpr uint64_t kPretransformedSalt = 0x5A5A;
constexpr uint64_t kQuadSalt = 0xC3C30000;

// A small draw whose every float2 input lies in 0..1 is sampled clamped (see the D3D12 backend's UnitTexcoords)
bool UnitTexcoords(const Assembled& a) {
    constexpr float kLo = -1e-4f, kHi = 1.0001f;
    if (!a.vertices.empty() || !a.vertex_count || a.vertex_count > 4096) return false;
    bool any = false;
    for (int r = 0; r < 16; r++) {
        const VertexElement& e = a.elements[size_t(r)];
        if (!(a.regs >> r & 1) || e.format != 16) continue;  // DXGI_FORMAT_R32G32_FLOAT
        const VertexBuffer& vb = a.buffers[e.buffer];
        if (!vb.src || !vb.stride || uint64_t(a.vertex_count) * vb.stride > vb.bytes) return false;
        for (uint32_t v = 0; v < a.vertex_count; v++) {
            float uv[2];
            std::memcpy(uv, vb.src + size_t(v) * vb.stride + e.offset, sizeof(uv));
            if (!(uv[0] >= kLo && uv[0] <= kHi && uv[1] >= kLo && uv[1] <= kHi)) return false;
        }
        any = true;
    }
    return any;
}

// the present pass: the front buffer over the bound viewport, each channel through the gamma lookup
const char* kPresentVs = R"(#version 460
layout(location = 0) out vec2 uv;
layout(std140, binding = 0) uniform P { vec4 part; };
void main() {
    vec2 t = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    uv = t * part.xy;
    gl_Position = vec4(t * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}
)";
const char* kDepthCopyPs = R"(#version 460
layout(location = 0) in vec2 uv;
layout(binding = 0) uniform sampler2D img;
void main() { gl_FragDepth = texture(img, uv).r; }
)";
// a depth target's Z24S8 as the console's A8R8G8B8 reads its bytes: A Z[23:16], R Z[15:8], G Z[7:0], B the stencil (0 here)
const char* kDepthAsColourPs = R"(#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
layout(binding = 0) uniform sampler2D img;
void main() {
    uint z = uint(clamp(texture(img, uv).r, 0.0, 1.0) * 16777215.0 + 0.5);
    o = vec4(float((z >> 8) & 255u), float(z & 255u), 0.0, float(z >> 16)) / 255.0;
}
)";
// a target's pixels one to one into its feedback copy (CT_LIGHT_BARRIERS=2)
const char* kFbCopyPs = R"(#version 460
layout(location = 0) out vec4 o;
layout(binding = 0) uniform sampler2D img;
void main() { o = texelFetch(img, ivec2(gl_FragCoord.xy), 0); }
)";
// One display pixel per BGRA8 texel with an identity gamma ramp.
const char* kPresentDirectPs = R"(#version 460
layout(location = 0) out vec4 o;
layout(binding = 0) uniform sampler2D img;
void main() { o = vec4(texelFetch(img, ivec2(gl_FragCoord.xy), 0).rgb, 1.0); }
)";
const char* kPresentPs = R"(#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
layout(binding = 0) uniform sampler2D img;
layout(binding = 1) uniform sampler2D lut;
void main() {
    ivec3 i = ivec3(clamp(texture(img, uv).rgb, 0.0, 1.0) * 255.0 + 0.5);
    o = vec4(texelFetch(lut, ivec2(i.r, 0), 0).r, texelFetch(lut, ivec2(i.g, 0), 0).g, texelFetch(lut, ivec2(i.b, 0), 0).b, 1.0);
}
)";

// the debug menu's text over the display picture, its panel translucent (the blend state's source alpha)
const char* kMenuPs = R"(#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
layout(binding = 0) uniform sampler2D img;
void main() { o = texture(img, uv); }
)";

class DekoBackend;
DekoBackend* g_self = nullptr;

class DekoBackend final : public Backend {
    const bool stats_ = perfstats::Enabled();
    Clock::time_point StatsStart() const { return stats_ ? Clock::now() : Clock::time_point{}; }

public:
    bool Init(uint32_t width, uint32_t height) override;
    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
               uint32_t stencil) override;
    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override;
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points, float, float) override;
    void Present(const Surface& front) override;
    void Sync(uint32_t data, uint32_t size) override;
    void SyncLate(uint32_t data) override;
    bool DeliverLate(uint32_t data) override;
    void RecordLate(uint32_t data) override;
    void Flush() override { Submit(true); }
    void SetGamma(const uint8_t* ramp) override {
        std::memcpy(ramp_, ramp, sizeof(ramp_));
        ramp_dirty_ = true;
    }
    void ClearReport() override { counted_.clear(); }
    void GetReport(uint32_t report) override {
        LOG_FIRST(4, "deko3d: visibility report %08X over %zu counted draws", report, counted_.size());
        reports_.push_back({report, counted_, frame_});
    }

    // until the GPU has drawn present number n, counted from 0
    void WaitFrame(uint64_t n);
    void ShutdownForExit();
    // present n drawn, not waiting: false while it is queued or not presented yet
    bool FrameDone(uint64_t n);
    bool ZeroCopy() const { return guest_mem_ != nullptr; }
    // for the title's busy checks (render_thread.cpp): what the GPU may still read in place
    static constexpr uint32_t kInPlaceSlots = 4096;
    std::atomic<uint64_t> in_place_va_[kInPlaceSlots] = {};  // by hash of the buffer's va: present + 1 last read
    std::atomic<uint64_t> in_place_any_[8] = {};             // by present % 8: present + 1 when it read anything in place
    static uint32_t InPlaceSlot(uint32_t va) { return (va * 0x9E3779B1u) >> 20; }
    uint64_t InPlaceFrame(uint32_t va) const { return in_place_va_[InPlaceSlot(va)].load(std::memory_order_acquire); }
    bool FrameReadInPlace(uint64_t n) const { return in_place_any_[n % 8].load(std::memory_order_acquire) == n + 1; }

private:
    struct Slot {
        DkFence fence{};
        bool pending = false;
        std::vector<Mem> cmd;  // command memory chunks; the first is added at frame start
        uint32_t cmd_next = 0;
        std::vector<Mem> ring;
        uint32_t ring_chunk = 0, ring_used = 0;
        std::vector<Mem> garbage;          // memory freed while the slot recorded
        std::vector<Mem> read_garbage;     // read back memory freed while the slot recorded
        std::vector<uint32_t> free_descs;  // image descriptors freed while the slot recorded
        std::vector<uint64_t> marks;       // the pass each GPU timestamp of the frame starts
        uint32_t spans = 0;                // span timestamps written this frame
        std::vector<uint32_t> mark_draws;  // draws (and blended draws << 16) recorded in each
    };
    struct Span {
        uint8_t* cpu;
        DkGpuAddr gpu;
    };

    static void AddCmdMemory(void* user, DkCmdBuf, size_t min);
    Slot& Cur() { return slots_[frame_ % kFrames]; }
    Span Upload(uint32_t size, uint32_t align = 256);
    void BeginFrame();
    void Submit(bool wait);
    void Barrier();
    void LightBarrier();
    void Hazard(Img& img, Access a);
    void HazardsDone(Img& img, Access a);

    // images
    bool CreateImage(Img& img, DkImageType type, DkImageFormat fmt, uint32_t w, uint32_t h, uint32_t d,
                     uint32_t levels, uint32_t flags);
    void FreeImage(Img& img);
    uint32_t AllocDesc(const Img& img);
    uint32_t SamplerSlot(const DkSampler& sm);
    void ImageView(const Img& img, DkImageView& v);
    void UploadPixels(Img& img, uint32_t level, uint32_t face, const uint8_t* px, uint32_t pitch, uint32_t w,
                      uint32_t h, uint32_t depth, uint32_t row_bytes, uint32_t rows);

    // targets
    Target* FindTarget(const Surface& s, bool depth);
    Target* EnsureTarget(const Surface& s, bool depth);
    void ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it);
    uint64_t SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const;
    void UploadTarget(Target& t, const Surface& s);
    bool BindTargets(const State& s);
    Target* draw_rt_ = nullptr;  // the draw's targets as BindTargets found them
    Target* draw_ds_ = nullptr;
    void BindRenderTargets(Target* rt, Target* ds);
    bool DepthCopy(const State& s);
    Img* DepthAsColour(Target& z);
    bool FeedbackDraw(Target& t);
    // the GPU draws into a depth target: what the CPU left in its memory counts as overwritten (once a frame)
    void DepthDrawn(Target& z) {
        z.drawn = true;
        if (z.cpu || z.sig_frame != frame_) z.sig = MemSig(z.data, z.bytes), z.sig_frame = frame_;
        z.cpu = false;
    }
    bool TargetStale(uint32_t data) const;
    bool ReadTarget(Target& t, std::vector<uint8_t>& px);
    bool ReadTargetInto(Target& t, const Mem& m);

    // draws
    void EnsureShaders(const State& s, const Assembled& a, DrawShaders& sh);
    // why the draw cannot go without its shaders while they compile (they compile blocking then), null when it can
    const char* KeepReason(const State& s) const;
    // KeepReason for the draw, worked out on the first ask: only a draw missing a shader asks
    const char* Keep(const State& s, DrawShaders& sh) const {
        if (!sh.keep_known) {
            sh.keep = KeepReason(s);
            sh.keep_known = true;
        }
        return sh.keep;
    }
    // the draw may go without its shaders while they compile
    bool Defer(const State& s, DrawShaders& sh) const { return shaders_.Async() && !Keep(s, sh); }
    // a draw left out while a shader of it compiles, and the base pass bookkeeping (Draw)
    void SkipCompiling(const State& s);
    // a target cleared whole this frame and within the few before: drawn afresh every frame (or every other, as the
    // swap chain's buffers are), so a draw missing from it is gone with the next clear
    bool Fresh(const Target* t) const {
        return t && t->cleared == frame_ + 1 && t->cleared_before && frame_ + 1 - t->cleared_before <= 4;
    }
    void ClearedWhole(Target& t) {
        if (t.cleared != frame_ + 1) t.cleared_before = t.cleared, t.cleared = frame_ + 1;
    }
    // the async shaders' draws: skipped while a shader compiles, skipped as a later pass (depth EQUAL) of a base
    // pass skipped so, kept by reason (their shaders compiled blocking); logged each second with CT_PERF_DIAG
    struct AsyncDraws {
        uint64_t skipped = 0, dependent = 0, kept = 0;
        uint64_t kept_by[6] = {};
        double sync_ms = 0;
    } async_;
    const Target* base_skipped_ = nullptr;  // this frame's last base pass into this target was skipped (async)
    uint64_t base_frame_ = 0;
    Clock::time_point async_t_ = StatsStart();
    void LogAsyncShaders();
    struct Stage {
        TexInfo info[4];
        const Img* img[4] = {};
        bool rt[4] = {};
        bool has[4] = {};    // desc[i] holds the stage's texture
        TextureDesc desc[4];
        float wide[4] = {};  // host texels per console texel of a target read into a smaller one, else 0
        float kx[4] = {1, 1, 1, 1}, ky[4] = {1, 1, 1, 1};  // host texels per guest texel of a sampled target
        float fx[4] = {1, 1, 1, 1}, fy[4] = {1, 1, 1, 1};  // the part of its image drawn this frame
        float hw[4] = {}, hh[4] = {};                       // its image's size
        bool blur[4] = {};
        bool align_glow = false;
    };
    void BindTexture(const State& s, int i, Stage& st, bool sampled);
    const Img* BindGuestTexture(const State& s, int i, const TextureDesc& d, const FormatInfo& fi, Stage& st);
    void SetSamplersAndTextures(const State& s, const Assembled& a, const Stage& st);
    void SetPipelineState(const State& s, const Assembled& a);
    void SetConstants(const State& s, const DrawShaders& sh, const Stage& st, uint32_t gw, uint32_t gh, bool points);
    void SetViewportScissor(const State& s, uint32_t gw);
    void DrawGeometry(const Assembled& a);
    void DeliverReports();

    // present
    void CreateSwapchain(uint32_t w, uint32_t h);
    void DestroySwapchain();
    void Screenshot(const Surface& front);
    void WriteTargetTga(Target& t, const char* suffix);
    void LogPerf();
    void LogCpu();
    void ReleaseOldTextures();
    void PresentPass(Target& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h);

    DkDevice dev_ = nullptr;
    DkQueue queue_ = nullptr;
    DkCmdBuf cmd_ = nullptr;
    Heap image_heap_, upload_heap_, read_heap_;
    Mem descs_;  // image descriptors then sampler descriptors
    Mem reports_mem_;
    uint32_t report_next_ = 0;
    std::vector<uint32_t> free_descs_;
    std::unordered_map<uint64_t, uint32_t> samplers_;
    uint32_t sampler_next_ = 0;
    uint64_t sampler_epoch_ = 1;
    struct LastSampler {
        DkSampler value{};
        uint64_t epoch = 0;
        uint32_t slot = 0;
    } last_sampler_[4];
    static constexpr bool draw_fast_ = true;
    uint64_t draw_epoch_ = 1;
    template<class T> bool Changed(dk::DrawCache<T>& cache, const T& value) {
        if (stats_) perf_.state_checks++;
        bool bind = cache.Update(value, draw_epoch_, draw_fast_);
        if (stats_) perf_.state_emits += bind;
        return bind;
    }
    dk::DrawCache<DkColorState> color_cache_;
    dk::DrawCache<DkBlendState> blend_cache_;
    dk::DrawCache<DkColorWriteState> write_cache_;
    dk::DrawCache<DkDepthStencilState> depth_cache_;
    dk::DrawCache<DkRasterizerState> raster_cache_;
    dk::DrawCache<std::array<float, 4>> blend_const_cache_;
    dk::DrawCache<std::array<float, 3>> depth_bias_cache_;
    dk::DrawCache<std::array<uint32_t, 3>> stencil_cache_;
    dk::DrawCache<std::array<const DkShader*, 3>> shader_cache_;
    dk::DrawCache<std::array<DkResHandle, 4>> texture_cache_;
    dk::DrawCache<DkViewport> viewport_cache_;
    dk::DrawCache<DkScissor> scissor_cache_;
    struct Attributes { std::array<DkVtxAttribState, 16> data{}; uint32_t count = 0; };
    struct Buffers { std::array<DkVtxBufferState, 16> data{}; uint32_t count = 0; };
    dk::DrawCache<Attributes> attrib_cache_;
    dk::DrawCache<Buffers> buffer_cache_;
    bool descs_dirty_ = false;
    uint64_t clock_ = 1;
    // CT_LIGHT_BARRIERS=1: a hazard between 3D draws alone (a target drawn, then sampled; sampled, then drawn) waits
    // for the fragments and drops the texture cache, without the full barrier's idle GPU and L2 flush; light_clock_
    // counts both kinds. 2: feedback copies drawn by the 3D engine too (FeedbackDraw), so theirs are light as well
    // Mode 3 limits fragment ordering to the small BGRA8 images used for glow.
#ifdef CT_IMAGE_SC3
    int light_barriers_ = 3;
#else
    int light_barriers_ = 0;
#endif
    // CT_FB_DRAW=0: the copy of a target a draw samples while drawing into it (the glow chain's up steps, the glow
    // composite onto the scene, the goggles' full screen passes) made by the 2D engine's blit, as before, rather than
    // drawn by the 3D engine (FeedbackDraw). The barriers stay what the hazards ask for either way; only the engine
    // that copies changes. The 2D engine moves about a pixel a clock: a 1280x720 copy took ~2 ms of the 640x480*
    // passes on the console (960x540 ~1.1 ms), the 3D engine's copy a tenth of that
    bool fb_draw_ = true;
    bool FbDrawn() const { return fb_draw_ || light_barriers_ == 2; }
    // CT_ALPHA_GUARD=1 (diagnostics): an alpha-only draw also blends its colour as ZERO, ONE, so a write mask the
    // GPU did not honour still leaves the colour as it was
    bool alpha_guard_ = false;
    // the debug menu (debug_menu.h): its values applied between frames (ApplyMenu), the draw skips behind one test
    uint32_t menu_gen_ = 0;
    int applied_[dbgmenu::kCount] = {};
    bool menu_skip_ = false;  // any of the skips below
    bool skip_alpha_only_ = false, skip_lit_ = false, skip_multiply_ = false, skip_glow_ = false;
    bool alpha_zero_ = false;  // alpha-only draws write their colour as 0
    bool stamp_fix_ = true, draw_barrier_ = false, draw_sync_ = true;  // either of them
    bool auto_diag_ = true;    // the periodic trace and the shots file's shots, as the env asks
    bool dump_now_ = false;    // this frame: a shot with every target and its alpha
    bool diag_saved_ = false;
    uint64_t trace_end_ = 0;   // a menu trace: the frame after it, diag_ back to diag_saved_ then
    bool zcull_on_ = true;
    uint64_t rcp_salt_ = 0;    // vertex shader keys with CT_RCP_CLAMP's text
    Img menu_img_;
    const DkShader* menu_ps_ = nullptr;
    std::vector<uint8_t> menu_px_;
    double last_gpu_ms_ = 0, last_frame_ms_ = 0;
    bool menu_frame_ = false;
    uint32_t menu_draws_ = 0;
    uint32_t draws_frame_ = 0;
    void ApplyMenu();
    bool MenuSkip(const State& s, const Stage& st) const;
    void DrawMenu();
    bool MakeQueue(bool zcull);
    uint64_t light_clock_ = 1;
    bool list_work_ = false;

    Slot slots_[kFrames];
    uint64_t frame_ = 0;  // presents so far; the frame being recorded uses slot frame_ % kFrames
    std::atomic<uint64_t> done_through_{0};  // presents 0 .. done_through_ - 1 are drawn
    // WaitGpuFrame, from the title's thread: present n's fence, at n % 4 with n + 1 beside it
    std::mutex present_m_;
    DkFence present_fence_[4]{};
    uint64_t present_n_[4] = {};
    std::atomic<uint64_t> wait_ns_{0};
    DkFence sync_fence_{};

    DkSwapchain swap_ = nullptr;
    Img swap_img_[3];
    uint32_t disp_w_ = 0, disp_h_ = 0;
    NWindow* win_ = nullptr;

    std::unordered_map<uint64_t, Target> targets_;
    std::unordered_map<uint32_t, uint64_t> target_used_;
    std::unordered_map<uint64_t, Tex> textures_;
    // One snapshot per texture stage. Palette edits need not go through a lock.
    struct PaletteSnapshot {
        uint32_t colours[256]{};
        size_t bytes = 0;
        uint64_t hash = 0;
    };
    PaletteSnapshot palettes_[4];
    Img dummy_[4];  // 2D, 2D, 3D, cube: a stage without a texture reads (0, 0, 0, 1)
    // the title's gamma ramp (red, green, blue, 256 each) as a 256 x 1 lookup the present pass reads, when not identity
    uint8_t ramp_[768] = {};
    bool ramp_dirty_ = false;
    bool ramp_identity_ = false;
    Img lut_;
    const DkShader* present_vs_ = nullptr;
    const DkShader* present_ps_ = nullptr;
    const DkShader* present_direct_ps_ = nullptr;
    const DkShader* quad_gs_ = nullptr;  // full screen passes drawn as triangles (dk::QuadGeometryGlsl)
    const DkShader* depth_copy_ps_ = nullptr;
    const DkShader* depth_colour_ps_ = nullptr;
    const DkShader* fb_copy_ps_ = nullptr;
    Target* bound_rt_ = nullptr;
    Target* bound_ds_ = nullptr;
    uint32_t guest_w_ = 640, guest_h_ = 480;
    // host pixels per guest pixel of every target: the guest's 640x480 (anamorphic 16:9 in the title's widescreen
    // mode) drawn at the 1280x720 internal resolution
    float sx_ = 1.0f, sy_ = 1.0f;
    uint32_t aniso_ = 4;  // CT_ANISO=<1-16>
    // a stage the pixel shader reads no texture from (SampledStages) binds the dummy: no upload, change check, feedback
    // copy or depth conversion for it, no hazard; CT_UNUSED_STAGES=1 prepares them all as before
    bool skip_unused_ = true;
    // CT_GLOW_TAPS=<n>: at most n taps per axis where a pass shrinks an upscaled target (kTexWide), 0 as many as cover it
    uint32_t glow_taps_ = 0;
    // CT_GLOW_FAST=<0-2>: such a stage's taps written out in its shader (1, dk::kTexTaps), and a stage sampling stage 0's
    // image at stage 0's point takes its result (2, dk::kTexShare); 0 loops over the taps in every stage as before
    int glow_fast_ = 2;
    // taps per axis of kTexWide stage i (SetConstants spreads them over its box)
    uint32_t WideTaps(const Stage& st, int i) const;
    void ShareWideTaps(const State& s, Stage& st) const;
    uint32_t HostW(uint32_t gw) const { return std::max(1u, uint32_t(std::lround(gw * sx_))); }
    uint32_t HostH(uint32_t gh) const { return std::max(1u, uint32_t(std::lround(gh * sy_))); }
    // dynamic resolution: a scaled target is drawn in its top left dyn_ part, set per frame from the GPU's time;
    // samples scale their coordinates into that part, and the present stretches it over the display
    float dyn_ = 1.0f, dyn_target_ = 15.0f;
    // the dynamic scale's floor (0.75, 960x540 of 1280x720) and the GPU time it holds
    float dyn_min_ = 0.75f, dyn_target_env_ = 15.0f;
    double dyn_ms_ = 0;
    uint32_t dyn_frames_ = 0;
    // the part of a scaled target drawing writes now, at this frame's dyn_
    uint32_t NowW(const Target& t) const { return t.img.w == t.gw ? t.gw : std::max(1u, uint32_t(std::lround(t.img.w * dyn_))); }
    uint32_t NowH(const Target& t) const { return t.img.h == t.gh ? t.gh : std::max(1u, uint32_t(std::lround(t.img.h * dyn_))); }
    // the part holding the target's picture: as large as when it was last drawn (reads, copies out, samples, present)
    uint32_t AW(const Target& t) const { return t.aw ? t.aw : NowW(t); }
    uint32_t AH(const Target& t) const { return t.ah ? t.ah : NowH(t); }
    // the target is drawn into now: its picture's part becomes this frame's
    void Drawn(Target& t) { t.aw = NowW(t), t.ah = NowH(t); }
    void DynamicResolution(double gpu_ms);
    Mem present_ubo_;
    // Eligible vertices use mem::GuestRamForGpu's mappable view: guest RAM is one GPU
    // memory block; a vertex range the guest has left alone for kZcStableFrames frames (same lock epoch, same sampled
    // bytes, a choice for speed only) is drawn in place, its bytes cleaned from the CPU's cache each frame; any other is
    // copied as before
    DkMemBlock guest_mem_ = nullptr;
    const uint8_t* guest_ptr_ = nullptr;
    uint32_t guest_size_ = 0;
    DkGpuAddr guest_gpu_ = 0;
    struct ZcRange {
        uint64_t sig = 0, epoch = 0, since = 0, seen = 0;
        uint64_t cleaned = 0;  // the frame (+1) its bytes were last cleaned to memory
    };
    std::unordered_map<uint64_t, ZcRange> zc_;
    bool zc_l2_ = false;          // this draw is the frame's first in place: the GPU's L2 may hold older bytes
    uint64_t zc_l2_frame_ = 0;    // the frame (+1) whose L2 invalidate was recorded
    bool InPlace(const VertexBuffer& b, DkGpuAddr& gpu);
    // which targets are drawn at the internal resolution: the guest's full screen ones (the scene, its depth, the
    // front buffers); the glow chain's and shadow maps' smaller targets stay at their guest size
    bool ScaleTarget(uint32_t gw, uint32_t gh) const { return gw == guest_w_ && gh == guest_h_; }
    // guest sized BGRA images that CPU pixels pass through on the way into a scaled target and out of it
    std::unordered_map<uint64_t, Img> staging_;
    Img* Staging(uint32_t w, uint32_t h);

    std::unordered_map<uint64_t, VertexVariant> vshaders_;
    std::unordered_map<uint64_t, const DkShader*> pshaders_;
    std::unordered_map<uint64_t, uint64_t> vpending_, ppending_;  // draw keys of shaders on the worker: their hashes
    uint64_t last_vs_key_ = 0, last_ps_key_ = 0;
    VertexVariant last_vs_;
    const DkShader* last_ps_ = nullptr;
    // the constant blocks last bound, in this frame's ring (0: none yet)
    std::array<std::array<float, 4>, 192> last_vc_{};
    DrawConstants last_dc_{};
    DkGpuAddr last_vc_gpu_ = 0, last_dc_gpu_ = 0;
    // the vertex constants and the draw constants live in one buffer each for the renderer's life; a draw pushes the
    // 16 byte registers that changed inline (pipelined: earlier draws keep the old values, after deko9's PushConstants)
    Mem vc_ubo_, dc_ubo_;
    bool consts_valid_ = false, all_constants_ = false;
    void PushRun(const Mem& ubo, void* shadow, const void* now, uint32_t off, uint32_t n);
    ShaderCache shaders_;
    Assembled asm_;

    struct Counted {
        uint32_t before, after;  // report slots
        float area;              // host samples per guest pixel of the target drawn
    };
    struct Report {
        uint32_t va;
        std::vector<Counted> counted;
        uint64_t frame;
    };
    std::vector<Counted> counted_;
    std::vector<Report> reports_;

    struct Late {
        Mem buf[kFrames + 1];
        uint64_t frame[kFrames + 1] = {};
        uint32_t gw = 0, gh = 0, next = 0;
        bool swizzled = false;
        uint64_t delivered = ~0ull;
        uint64_t delivered_sig = 0;  // MemSig of guest memory right after DeliverLate wrote it
        bool sig_ready = false;
    };
    std::unordered_map<uint32_t, Late> late_;
    std::mutex late_m_;  // DeliverLate runs on the title's thread

    struct Perf {
        double draw = 0, present = 0, sync = 0, wait = 0, texup = 0, compile = 0;
        double assemble = 0, bind = 0, consts = 0, geometry = 0;  // parts of draw
        uint64_t draws = 0, upload = 0, texups = 0, barriers = 0, syncs = 0, compiles = 0;
        uint64_t state_checks = 0, state_emits = 0, sampler_hits = 0, light_barriers = 0;
        uint64_t constant_runs = 0, constant_bytes = 0;
    } perf_;
    // what the draws asked for, to find anything dropped or unsupported (logged with the perf lines)
    struct Census {
        uint64_t drop_asm = 0, drop_target = 0, drop_shader = 0, drop_vfmt = 0;
        uint64_t stage_tex[4] = {}, stage_unused[4] = {}, no_desc = 0, bad_fmt = 0, decode_fail = 0, dummy_kind_mismatch = 0;
        uint64_t cube = 0, vol = 0, p8 = 0, p8_nopal = 0, dxt = 0, linear = 0, mipped = 0, mips_dropped = 0, rt = 0, shadow = 0, wide = 0;
        uint64_t prog = 0, ff = 0, final_comb = 0, modes[32] = {}, ffops[32] = {};
        uint64_t alphatest = 0, blend = 0, points = 0, lines = 0, fog = 0, aniso = 0, lodbias = 0, specular = 0, wire = 0;
        uint32_t bad_formats[8] = {};
        uint64_t fb_copies = 0, fb_direct = 0, zcull_flips = 0;
        uint64_t zc_bytes = 0, zc_copied = 0, zc_cleaned = 0, zc_not_guest = 0, zc_misaligned = 0, zc_dynamic = 0;
        double fb_mb = 0;
    } census_;
    void CountDraw(const State& s, const Assembled& a, const PixelKey& pk, const Stage& st);
    void LogCensus(double n);
    Clock::time_point perf_t_ = StatsStart();
    Clock::time_point last_present_t_ = perf_t_;
    std::vector<float> intervals_;  // ms between presents since the last perf line
    // GPU timestamps of each slot's frame start and end, in reports_mem_ past the counter slots
    double gpu_ms_ = 0;
    std::unordered_map<uint64_t, double> pass_ms_;  // GPU ms by pass label since the last perf line
    std::string pass_seq_;                          // one frame's passes in order, for the log
    // one frame in kShaderFrame, GPU ms and draws by pixel shader (kShaderMark labels), what each is, and the frames
    struct ShaderTime {
        double ms = 0;
        uint32_t draws = 0;
    };
    std::unordered_map<uint64_t, ShaderTime> shader_ms_;
    std::unordered_map<uint64_t, std::string> shader_what_;
    uint32_t shader_frames_ = 0;
    uint64_t shader_marked_ = 0;  // the label of the frame's last shader mark, 0 after a pass mark
    // CT_RENDER_DIAG=1: the census of what draws use, the pass and draw descriptions, target dumps with the shots
    bool diag_ = false;
    // CT_PERF_DIAG=1 (or the render diagnostics): the GPU time of each pass, a timestamp at each target change
    bool passes_ = false;
    uint64_t trace_every_ = 600;  // CT_TRACE_EVERY: the frames whose draws the diagnostics describe, one in this many
    // CT_TRACE_FRAMES=lo-hi, or CT_TRACE_SECONDS=lo-hi from the renderer's start: every frame in that range as well
    uint64_t trace_lo_ = 0, trace_hi_ = 0;
    double trace_t_lo_ = 0, trace_t_hi_ = 0;
    bool trace_now_ = false;
    Clock::time_point started_ = Clock::now();
    bool Traced() const {
        return (auto_diag_ && frame_ % trace_every_ == 2) || trace_now_ || (frame_ >= trace_lo_ && frame_ < trace_hi_);
    }
    bool roi_ = false;
    unsigned roi_window_ = 0, roi_samples_ = 0;
    double roi_elapsed_ = 0, roi_frames_ = 0, roi_gpu_ = 0, roi_gpu_frames_ = 0;
    double roi_capture_ = 0, roi_record_ = 0;
    u64 roi_render_ticks_ = 0, roi_game_ticks_ = 0;
    Handle roi_game_handle_ = INVALID_HANDLE;

    bool draw_quad_ = false;
    // targets in a compressible memory kind (deko9's r_deko9RtCompression, on by default there): the memory controller
    // compresses colour and depth for every GPU engine, only the CPU would see other bytes and it never maps a target
    uint32_t rt_compress_ = DkImageFlags_HwCompression;
    void Mark(uint64_t label);
    uint32_t MarkSlot(uint32_t i) const { return kReportSlots + kSpanSlots * kFrames + uint32_t(frame_ % kFrames) * kMarks + i; }
    uint32_t SpanSlot(uint32_t i) const { return kReportSlots + uint32_t(frame_ % kFrames) * kSpanSlots + i; }
    // the GPU's time for the frame: timestamps around each list it runs, so neither a read back's wait nor the
    // recording after it counts
    void SpanTimestamp();
    uint32_t gpu_frames_ = 0;
    uint32_t shot_every_ = 0;
    Clock::time_point shot_check_ = Clock::now();
    bool cpu_diag_ = false;
    ctdiag::CpuInterval cpu_game_, cpu_render_;
};

// --- device, frames, memory ---

bool DekoBackend::Init(uint32_t width, uint32_t height) {
    guest_w_ = width;
    guest_h_ = height;
    {
        unsigned rw = 1280, rh = 720;
#ifdef CT_RENDER_DIAGNOSTICS
        diag_ = true;
#endif
        // or CT_RENDER_DIAG=1 (env.txt): the same without a rebuild
        if (const char* e = std::getenv("CT_RENDER_DIAG"); e && *e == '1') diag_ = true;
        if (const char* e = std::getenv("CT_TRACE_EVERY"); e && std::atoi(e) > 2) trace_every_ = uint64_t(std::atoi(e));
        if (const char* e = std::getenv("CT_TRACE_FRAMES")) {
            unsigned long long lo = 0, hi = 0;
            if (std::sscanf(e, "%llu-%llu", &lo, &hi) == 2) trace_lo_ = lo, trace_hi_ = hi + 1;
        }
        if (const char* e = std::getenv("CT_TRACE_SECONDS")) std::sscanf(e, "%lf-%lf", &trace_t_lo_, &trace_t_hi_);
        if (const char* e = std::getenv("CT_PERF_DIAG"); e && *e == '1') passes_ = true;
        if (const char* e = std::getenv("CT_CPU_DIAG"); e && *e == '1')
            cpu_diag_ = true, LOGI("deko3d: paired CPU service counters enabled (no sampling)");
        if (const char* e = std::getenv("CT_RT_COMPRESS"); e && *e == '0') rt_compress_ = 0;
        if (const char* e = std::getenv("CT_LIGHT_BARRIERS"); e && *e >= '0' && *e <= '3') light_barriers_ = *e - '0';
        if (const char* e = std::getenv("CT_ALL_CONSTANTS"); e && *e == '1') all_constants_ = true;
        if (const char* e = std::getenv("CT_UNUSED_STAGES"); e && *e == '1') skip_unused_ = false;
        if (const char* e = std::getenv("CT_ALPHA_GUARD"); e && *e == '1') alpha_guard_ = true, LOGI("deko3d: alpha guard on");
        if (const char* e = std::getenv("CT_ANISO"); e && *e) aniso_ = uint32_t(std::clamp(std::atoi(e), 1, 16));
        if (const char* e = std::getenv("CT_GLOW_TAPS"); e && *e) glow_taps_ = uint32_t(std::clamp(std::atoi(e), 1, 8));
        if (const char* e = std::getenv("CT_GLOW_FAST"); e && *e >= '0' && *e <= '2') glow_fast_ = *e - '0';
        if (const char* e = std::getenv("CT_FB_DRAW"); e && *e == '0') fb_draw_ = false, LOGI("deko3d: feedback copies blitted");
        if (light_barriers_ || !skip_unused_ || glow_taps_ || glow_fast_ != 2)
            LOGI("deko3d: light barriers %d, unused stages skipped %d, glow taps %u, glow shrink %d", light_barriers_,
                 int(skip_unused_), glow_taps_, glow_fast_);
        // a fixed render scale (0.75 to 1) in place of the dynamic one
        if (const char* e = std::getenv("CT_DYN_RES"); e && *e) {
            dyn_ = std::clamp(float(std::atof(e)), std::min(dyn_min_, 0.75f), 1.0f);
            dyn_target_ = 0;
        }
#ifdef CT_ROI_BUILD
        roi_ = true;
        dyn_target_ = 0;
        diag_ = false;
        LOGI("ROI: fixed 1280x720; production draw cache enabled; manual input");
        LOGI("ROI: keep scene/camera repeatable; title_active_wall is wall time, not CPU time; GPU spans may overlap");
#endif
        sx_ = float(rw) / float(width);
        sy_ = float(rh) / float(height);
    }
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
    dm.cbDebug = [](void*, const char* ctx, DkResult r, const char* msg) { LOGE("deko3d: %s: %d %s", ctx, int(r), msg ? msg : ""); };
    dev_ = dkDeviceCreate(&dm);
    if (!dev_) return false;
    image_heap_.Init(dev_, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, 64u << 20);
    upload_heap_.Init(dev_, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, kRingChunk);
    read_heap_.Init(dev_, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached, 4u << 20);

    // CT_ZCULL=0: no depth and stencil cull (the emulators have none, a stale one shows on the console only)
    if (const char* e = std::getenv("CT_ZCULL"); e && *e == '0') {
        zcull_on_ = false;
        LOGI("deko3d: zcull off");
    }
    if (!MakeQueue(zcull_on_)) return false;

    DkCmdBufMaker cm;
    dkCmdBufMakerDefaults(&cm, dev_);
    cm.userData = this;
    cm.cbAddMem = AddCmdMemory;
    cmd_ = dkCmdBufCreate(&cm);

    uint32_t desc_bytes = kImageDescs * sizeof(DkImageDescriptor) + kSamplerDescs * sizeof(DkSamplerDescriptor);
    if (!upload_heap_.Alloc(desc_bytes, 256, descs_) || !upload_heap_.Alloc((kReportSlots + kSpanSlots * kFrames + kFrames * kMarks) * 16, 256, reports_mem_)) return false;
    if (!upload_heap_.Alloc(AlignUp(sizeof(last_vc_), 256), DK_UNIFORM_BUF_ALIGNMENT, vc_ubo_) ||
        !upload_heap_.Alloc(AlignUp(sizeof(DrawConstants), 256), DK_UNIFORM_BUF_ALIGNMENT, dc_ubo_) ||
        !upload_heap_.Alloc(256, DK_UNIFORM_BUF_ALIGNMENT, present_ubo_))
        return false;
    std::memset(descs_.cpu, 0, desc_bytes);
    std::memset(reports_mem_.cpu, 0, (kReportSlots + kSpanSlots * kFrames + kFrames * kMarks) * 16);
    for (uint32_t i = kImageDescs; i-- > 0;) free_descs_.push_back(i);

    {
        mem::GuestRam g = mem::GuestRamForGpu();
        // CT_ZERO_COPY=0: every guest surface copied, as on Ryubing (which cannot map guest RAM for the GPU)
        const char* zc = std::getenv("CT_ZERO_COPY");
        if (g.gpu_mappable && !(zc && *zc == '0')) {
            DkMemBlockMaker m;
            dkMemBlockMakerDefaults(&m, dev_, g.size);
            m.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached;
            m.storage = g.ptr;
            guest_mem_ = dkMemBlockCreate(&m);
        }
        if (guest_mem_) {
            guest_ptr_ = g.ptr;
            guest_size_ = g.size;
            guest_gpu_ = dkMemBlockGetGpuAddr(guest_mem_);
        }
        LOGI("deko3d: zero copy %s (guest RAM %p, %u MB, mappable %d)", guest_mem_ ? "on" : "off", static_cast<void*>(g.ptr),
             g.size >> 20, int(g.gpu_mappable));
    }
    shaders_.Init(dev_, "sdmc:/switch/chaostheory/shaders", dk::kGeneratorVersion);
    win_ = nwindowGetDefault();
    bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    CreateSwapchain(docked ? 1920 : 1280, docked ? 1080 : 720);

    BeginFrame();
    // unbound stages: 1x1 (0, 0, 0, 1) of each kind
    static const uint8_t black[4 * 6] = {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255};
    for (int k = 0; k < 4; k++) {
        DkImageType type = k == kTex3D ? DkImageType_3D : k == kTexCube ? DkImageType_Cubemap : DkImageType_2D;
        CreateImage(dummy_[k], type, DkImageFormat_BGRA8_Unorm, 1, 1, type == DkImageType_Cubemap ? 6 : 1, 1,
                    type == DkImageType_3D ? 0 : DkImageFlags_Usage2DEngine);
        for (uint32_t f = 0; f < (type == DkImageType_Cubemap ? 6u : 1u); f++) UploadPixels(dummy_[k], 0, f, black, 4, 1, 1, 1, 4, 1);
    }
    CreateImage(lut_, DkImageType_2D, DkImageFormat_BGRA8_Unorm, 256, 1, 1, 1, DkImageFlags_Usage2DEngine);
    // the present samples it whether or not the title set a ramp: the identity until it does
    for (int i = 0; i < 768; i++) ramp_[i] = uint8_t(i);
    ramp_dirty_ = true;
    present_vs_ = shaders_.Get(ShaderCache::kVertex, kPresentVs);
    present_ps_ = shaders_.Get(ShaderCache::kFragment, kPresentPs);
    present_direct_ps_ = shaders_.Get(ShaderCache::kFragment, kPresentDirectPs);
    quad_gs_ = shaders_.Get(ShaderCache::kGeometry, dk::QuadGeometryGlsl());
    Submit(true);
    if (FILE* f = std::fopen("sdmc:/switch/chaostheory/shots", "r")) {
        unsigned every = 0;
        if (std::fscanf(f, "%u", &every) == 1) shot_every_ = every;
        std::fclose(f);
    }
    {
        // the debug menu starts from what the env set
        int v[dbgmenu::kCount] = {};
        v[dbgmenu::kZcull] = zcull_on_;
        v[dbgmenu::kRcpClamp] = dk::g_rcp_clamp;
        v[dbgmenu::kDynRes] = dyn_target_ > 0 ? 0 : dyn_ >= 0.875f ? 1 : 2;
        v[dbgmenu::kLightBarriers] = light_barriers_;
        v[dbgmenu::kFbDraw] = fb_draw_;
        v[dbgmenu::kGlowTaps] = int(glow_taps_);
        v[dbgmenu::kGlowFast] = glow_fast_;
        v[dbgmenu::kAniso] = int(aniso_);
        v[dbgmenu::kAlphaGuard] = alpha_guard_;
        v[dbgmenu::kAutoDiag] = 1;
        v[dbgmenu::kStampFix] = 1;
        v[dbgmenu::kRtCompress] = rt_compress_ != 0;
        const char* zc = std::getenv("CT_ZERO_COPY");
        v[dbgmenu::kZeroCopy] = !(zc && *zc == '0');
        const char* ss = std::getenv("CT_SAFE_SCHED");
        v[dbgmenu::kSafeSched] = ss && *ss == '1';
        std::memcpy(applied_, v, sizeof(v));
        rcp_salt_ = dk::g_rcp_clamp ? 0x5C1A3F0000000000ull : 0;
        dbgmenu::SetDefaults(v);
        menu_gen_ = dbgmenu::Generation();
    }
    g_self = this;
    LOGI("deko3d: renderer up, guest %ux%u drawn at %ux%u, display %ux%u, anisotropy %u", width, height, HostW(width), HostH(height),
         disp_w_, disp_h_, aniso_);
    return true;
}

void DekoBackend::CreateSwapchain(uint32_t w, uint32_t h) {
    for (Img& img : swap_img_) {
        DkImageLayoutMaker lm;
        dkImageLayoutMakerDefaults(&lm, dev_);
        lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = w;
        lm.dimensions[1] = h;
        dkImageLayoutInitialize(&img.layout, &lm);
        image_heap_.Alloc(uint32_t(dkImageLayoutGetSize(&img.layout)), dkImageLayoutGetAlignment(&img.layout), img.mem);
        dkImageInitialize(&img.image, &img.layout, img.mem.block, img.mem.offset);
        img.w = w;
        img.h = h;
        img.fmt = DkImageFormat_RGBA8_Unorm;
    }
    const DkImage* imgs[3] = {&swap_img_[0].image, &swap_img_[1].image, &swap_img_[2].image};
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, dev_, win_, imgs, 3);
    swap_ = dkSwapchainCreate(&sm);
    dkSwapchainSetSwapInterval(swap_, 1);
    disp_w_ = w;
    disp_h_ = h;
}

// the queue is idle
void DekoBackend::DestroySwapchain() {
    dkSwapchainDestroy(swap_);
    swap_ = nullptr;
    for (Img& img : swap_img_) {
        image_heap_.Free(img.mem);
        img = Img{};
    }
}

void DekoBackend::AddCmdMemory(void* user, DkCmdBuf cmd, size_t min) {
    auto* self = static_cast<DekoBackend*>(user);
    Slot& slot = self->Cur();
    if (slot.cmd_next >= slot.cmd.size() || slot.cmd[slot.cmd_next].size < min) {
        Mem m;
        if (!self->upload_heap_.Alloc(std::max<uint32_t>(kCmdChunk, AlignUp(uint32_t(min), 4096)), 256, m)) return;
        slot.cmd.insert(slot.cmd.begin() + slot.cmd_next, m);
    }
    const Mem& m = slot.cmd[slot.cmd_next++];
    dkCmdBufAddMemory(cmd, m.block, m.offset, m.size);
}

// the slot of the frame about to be recorded: its previous use done, its memory free again
void DekoBackend::BeginFrame() {
    ++draw_epoch_;
    Slot& slot = Cur();
    if (slot.pending) {
        auto t = StatsStart();
        dkFenceWait(&slot.fence, -1);
        if (stats_) perf_.wait += Ms(t);
        slot.pending = false;
        // GPU timer ticks (614.4 MHz) to ms
        uint64_t b = 0, busy = 0;
        for (uint32_t i = 0; i + 1 < slot.spans; i += 2) {
            uint64_t t0, t1;
            std::memcpy(&t0, reports_mem_.cpu + SpanSlot(i) * 16 + 8, 8);
            std::memcpy(&t1, reports_mem_.cpu + SpanSlot(i + 1) * 16 + 8, 8);
            if (t1 > t0) busy += t1 - t0;
            b = t1;
        }
        if (busy) {
            double ms = double(busy) * 625.0 / 384.0 / 1e6;
            if (stats_) {
                gpu_ms_ += ms;
                gpu_frames_++;
            }
            last_gpu_ms_ = ms;
            DynamicResolution(ms);
        }
        // each pass from its mark to the next, the last to the frame's end; a shader mark's time is its pass's too
        uint64_t pass = 0;
        bool shaders = false;
        for (size_t m = 0; m < slot.marks.size(); m++) {
            uint64_t t0, t1;
            std::memcpy(&t0, reports_mem_.cpu + MarkSlot(uint32_t(m)) * 16 + 8, 8);
            if (m + 1 < slot.marks.size()) std::memcpy(&t1, reports_mem_.cpu + MarkSlot(uint32_t(m + 1)) * 16 + 8, 8);
            else t1 = b;
            double ms = t1 > t0 ? double(t1 - t0) * 625.0 / 384.0 / 1e6 : 0.0;
            if (slot.marks[m] & kShaderMark) {
                ShaderTime& st = shader_ms_[slot.marks[m]];
                st.ms += ms;
                st.draws += slot.mark_draws[m] & 0xFFFF;
                shaders = true;
                if (pass) pass_ms_[pass] += ms;
                continue;
            }
            pass = slot.marks[m];
            pass_ms_[pass] += ms;
            if (((diag_ && auto_diag_) || passes_) && frame_ % 300 == 0 && m < 48) {
                // a frame's passes in order, every few seconds
                char one[96];
                uint64_t l = slot.marks[m];
                char what[32];
                if (l == 1 || l == 5) std::snprintf(what, sizeof(what), "%s", l == 1 ? "present" : "display-wait");
                else std::snprintf(what, sizeof(what), "%ux%u%s%s", uint32_t(l >> 32), uint32_t(l >> 16) & 0xFFFF, l & 4 ? "*" : "",
                                   l & 2 ? "+z" : "");
                std::snprintf(one, sizeof(one), " [%zu %s %u/%u %.2f]", m, what, slot.mark_draws[m] & 0xFFFF, slot.mark_draws[m] >> 16,
                              t1 > t0 ? double(t1 - t0) * 625.0 / 384.0 / 1e6 : 0.0);
                pass_seq_ += one;
            }
        }
        if (shaders) shader_frames_++;
        if (!pass_seq_.empty()) {
            LOGI("deko3d: passes (target draws/blended ms):%s", pass_seq_.c_str());
            pass_seq_.clear();
        }
    }
    if (frame_ >= kFrames) done_through_.store(std::max<uint64_t>(done_through_.load(), frame_ - kFrames + 1));
    for (const Mem& m : slot.garbage) {
        // command and ring chunks never come here; everything else is image memory or read back memory
        if (m.size) image_heap_.Free(m);
    }
    slot.garbage.clear();
    for (const Mem& m : slot.read_garbage) read_heap_.Free(m);
    slot.read_garbage.clear();
    for (uint32_t d : slot.free_descs) free_descs_.push_back(d);
    slot.free_descs.clear();
    slot.marks.clear();
    slot.mark_draws.clear();
    slot.ring_chunk = 0;
    slot.ring_used = 0;
    slot.cmd_next = 0;
    dkCmdBufClear(cmd_);
    AddCmdMemory(this, cmd_, kCmdChunk);
    dkCmdBufBindImageDescriptorSet(cmd_, descs_.gpu, kImageDescs);
    dkCmdBufBindSamplerDescriptorSet(cmd_, descs_.gpu + kImageDescs * sizeof(DkImageDescriptor), kSamplerDescs);
    bound_rt_ = bound_ds_ = nullptr;
    last_vc_gpu_ = last_dc_gpu_ = 0;
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, vc_ubo_.gpu, vc_ubo_.size);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 1, dc_ubo_.gpu, dc_ubo_.size);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Fragment, 1, dc_ubo_.gpu, dc_ubo_.size);
    Cur().spans = 0;
    SpanTimestamp();
    DeliverReports();
}

DekoBackend::Span DekoBackend::Upload(uint32_t size, uint32_t align) {
    Slot& slot = Cur();
    if (stats_) perf_.upload += size;
    for (;;) {
        if (slot.ring_chunk < slot.ring.size()) {
            Mem& m = slot.ring[slot.ring_chunk];
            uint32_t at = AlignUp(slot.ring_used, align);
            if (uint64_t(at) + size <= m.size) {
                slot.ring_used = at + size;
                return {m.cpu + at, m.gpu + at};
            }
            if (slot.ring_used == 0 && size > m.size) {
                // a chunk too small for this alone: a bigger one in its place, the small one goes with the frame
                Mem big;
                if (!upload_heap_.Alloc(AlignUp(size, 4096), 256, big)) return {nullptr, 0};
                slot.ring.insert(slot.ring.begin() + slot.ring_chunk, big);
                continue;
            }
            slot.ring_chunk++;
            slot.ring_used = 0;
            continue;
        }
        Mem m;
        if (!upload_heap_.Alloc(std::max(kRingChunk, AlignUp(size, 4096)), 256, m)) {
            LOGE("deko3d: upload ring out of memory");
            return {nullptr, 0};
        }
        slot.ring.push_back(m);
    }
}

// the recorded commands to the GPU; wait: until it ran them
void DekoBackend::SpanTimestamp() {
    Slot& slot = Cur();
    if (slot.spans >= kSpanSlots) return;
    dkCmdBufReportCounter(cmd_, DkCounter_Timestamp, reports_mem_.gpu + SpanSlot(slot.spans++) * 16);
}

void DekoBackend::Submit(bool wait) {
    // the list's end; the commands after it open a new span (the last pair is cut when they would not fit)
    if (Cur().spans % 2 == 1 && Cur().spans + 2 < kSpanSlots) SpanTimestamp();
    DkCmdList list = dkCmdBufFinishList(cmd_);
    dkQueueSubmitCommands(queue_, list);
    if (wait) {
        dkQueueSignalFence(queue_, &sync_fence_, true);
        dkQueueFlush(queue_);
        auto t = StatsStart();
        dkFenceWait(&sync_fence_, -1);
        if (stats_) perf_.wait += Ms(t);
    } else {
        dkQueueFlush(queue_);
    }
    if (Cur().spans % 2 == 0 && Cur().spans + 2 < kSpanSlots) SpanTimestamp();
}

// every engine's work done and the texture cache dropped; L2 stays: it is shared by every GPU engine, and deko3d
// invalidates it at each queue flush for what the CPU wrote
void DekoBackend::Barrier() {
    dkCmdBufBarrier(cmd_, DkBarrier_Full, DkInvalidateFlags_Image);
    clock_++;
    light_clock_++;
    if (stats_) perf_.barriers++;
}

// the 3D engine's own writes and reads ordered: its fragments done, the texture cache dropped; L2 is shared by every
// GPU engine, and deko3d invalidates it at each queue flush for what the CPU wrote
void DekoBackend::LightBarrier() {
    dkCmdBufBarrier(cmd_, DkBarrier_Fragments, DkInvalidateFlags_Image);
    light_clock_++;
    if (stats_) perf_.light_barriers++;
}

// before an access to img: a barrier when an access of this epoch conflicts with it (deko9's HazardCheck)
void DekoBackend::Hazard(Img& img, Access a) {
    uint64_t c = clock_;
    const bool small_color = img.fmt == DkImageFormat_BGRA8_Unorm && img.w == img.h &&
        img.w >= 16 && img.w <= 256 && !(img.w & (img.w - 1));
    if (light_barriers_ && (light_barriers_ != 3 || small_color)) {
        // the copy and 2D engines are ordered by full barriers only: any of their accesses on either side takes one
        uint64_t l = light_clock_;
        bool full = false, light = false;
        switch (a) {
            case Access::Sample: full = img.copy_write == c, light = img.render3d == l; break;
            case Access::Render: full = img.copy_write == c || img.copy_read == c, light = img.sample3d == l; break;
            case Access::CopyRead: full = img.render == c || img.copy_write == c; break;
            case Access::CopyWrite: full = img.read == c || img.render == c; break;
        }
        if (full) Barrier();
        else if (light) LightBarrier();
        HazardsDone(img, a);
        return;
    }
    bool hit = false;
    switch (a) {
        case Access::Sample: hit = img.copy_write == c || img.render == c; break;
        case Access::Render: hit = img.copy_write == c || img.read == c; break;
        case Access::CopyRead: hit = img.render == c || img.copy_write == c; break;
        case Access::CopyWrite: hit = img.read == c || img.render == c; break;
    }
    if (hit) Barrier();
    HazardsDone(img, a);
}

void DekoBackend::HazardsDone(Img& img, Access a) {
    switch (a) {
        case Access::Sample: img.read = clock_, img.sample3d = light_clock_; break;
        case Access::CopyRead: img.read = clock_, img.copy_read = clock_; break;
        case Access::Render: img.render = clock_, img.render3d = light_clock_, img.writes++; break;
        case Access::CopyWrite: img.copy_write = clock_, img.writes++; break;
    }
}

// --- images ---

bool DekoBackend::CreateImage(Img& img, DkImageType type, DkImageFormat fmt, uint32_t w, uint32_t h, uint32_t d,
                              uint32_t levels, uint32_t flags) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, dev_);
    lm.type = type;
    lm.flags = flags;
    lm.format = fmt;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    lm.dimensions[2] = type == DkImageType_Cubemap ? 6 : type == DkImageType_3D ? d : 1;
    lm.mipLevels = levels;
    bool bc = fmt == DkImageFormat_RGBA_BC1 || fmt == DkImageFormat_RGBA_BC2 || fmt == DkImageFormat_RGBA_BC3;
    if (bc && type == DkImageType_2D) {
        // deko3d's own tile height for block compressed images disagrees with the copy engine's for some heights
        // (6 to 8 block rows): the standard block linear height (from deko9)
        uint32_t gobs = ((h + 3) / 4 + 7) / 8;
        uint32_t tile = DkTileSize_SixteenGobs;
        while (tile && (1u << (tile - 1)) >= gobs) --tile;
        lm.flags |= DkImageFlags_CustomTileSize;
        lm.tileSize = DkTileSize(tile);
    }
    dkImageLayoutInitialize(&img.layout, &lm);
    uint64_t size = dkImageLayoutGetSize(&img.layout);
    if (size > 0xFFFFFFFFull || !image_heap_.Alloc(uint32_t(size), dkImageLayoutGetAlignment(&img.layout), img.mem)) {
        LOGE("deko3d: no memory for a %ux%u image", w, h);
        return false;
    }
    dkImageInitialize(&img.image, &img.layout, img.mem.block, img.mem.offset);
    img.fmt = fmt;
    img.type = type;
    img.w = w;
    img.h = h;
    img.d = d;
    img.levels = levels;
    img.depth = fmt == DkImageFormat_Z24S8;
    img.desc = AllocDesc(img);
    return img.desc != ~0u;
}

// memory and descriptor go once the frames using them are done
void DekoBackend::FreeImage(Img& img) {
    if (!img.live()) return;
    Cur().garbage.push_back(img.mem);
    if (img.desc != ~0u) Cur().free_descs.push_back(img.desc);
    img = Img{};
}

void DekoBackend::ImageView(const Img& img, DkImageView& v) {
    dkImageViewDefaults(&v, &img.image);
    if (img.depth) v.dsSource = DkDsSource_Depth;
}

uint32_t DekoBackend::AllocDesc(const Img& img) {
    if (free_descs_.empty()) {
        LOGE("deko3d: out of image descriptors");
        return ~0u;
    }
    uint32_t d = free_descs_.back();
    free_descs_.pop_back();
    DkImageView v;
    ImageView(img, v);
    auto* table = reinterpret_cast<DkImageDescriptor*>(descs_.cpu);
    dkImageDescriptorInitialize(&table[d], &v, false, false);
    descs_dirty_ = true;
    return d;
}

uint32_t DekoBackend::SamplerSlot(const DkSampler& sm) {
    uint64_t key = Hash(&sm, sizeof(sm));
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    if (sampler_next_ >= kSamplerDescs) {
        // every slot taken: frames in flight may still use them, so wait for the GPU before writing over them
        Submit(true);
        samplers_.clear();
        ++sampler_epoch_;
        sampler_next_ = 0;
    }
    uint32_t slot = sampler_next_++;
    auto* table = reinterpret_cast<DkSamplerDescriptor*>(descs_.cpu + kImageDescs * sizeof(DkImageDescriptor));
    dkSamplerDescriptorInitialize(&table[slot], &sm);
    samplers_[key] = slot;
    descs_dirty_ = true;
    return slot;
}

// rows of px (pitch bytes apart, row_bytes each, rows per slice) into level and face of img through the ring
void DekoBackend::UploadPixels(Img& img, uint32_t level, uint32_t face, const uint8_t* px, uint32_t pitch, uint32_t w,
                               uint32_t h, uint32_t depth, uint32_t row_bytes, uint32_t rows) {
    uint32_t bytes = row_bytes * rows * depth;
    Span sp = Upload(bytes, 256);
    if (!sp.cpu) return;
    for (uint32_t z = 0; z < depth; z++)
        for (uint32_t y = 0; y < rows; y++)
            std::memcpy(sp.cpu + (size_t(z) * rows + y) * row_bytes, px + (size_t(z) * rows + y) * pitch, row_bytes);
    Hazard(img, Access::CopyWrite);
    DkImageView v;
    dkImageViewDefaults(&v, &img.image);
    v.mipLevelOffset = uint8_t(level);
    v.mipLevelCount = 1;
    DkImageRect r{0, 0, 0, w, h, depth};
    if (img.type == DkImageType_Cubemap) r.z = face, r.depth = 1;
    DkCopyBuf cb{sp.gpu, 0, 0};
    dkCmdBufCopyBufferToImage(cmd_, &cb, &v, &r, 0);
    list_work_ = true;
}

// --- targets ---

constexpr int kKeyWidthShift = 34;
constexpr int kKeyHeightShift = 48;

// a smaller depth surface laid on the depth buffer's memory is a target of its own
uint64_t DekoBackend::SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const {
    uint64_t key = TargetMapKey(data, depth);
    if (!(depth && (gw != guest_w_ || gh != guest_h_))) return key;
    return key | uint64_t(gw) << kKeyWidthShift | uint64_t(gh) << kKeyHeightShift;
}

Target* DekoBackend::FindTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint32_t data = mem::VirtualFromPhysical(s.data), gw, gh;
    SurfaceSize(s, gw, gh);
    auto it = targets_.find(SizedTargetKey(data, depth, gw, gh));
    if (it == targets_.end() || it->second.gw != gw || it->second.gh != gh) return nullptr;
    target_used_[data] = frame_;
    return &it->second;
}

void DekoBackend::ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it) {
    if (bound_rt_ == &it->second || bound_ds_ == &it->second) bound_rt_ = bound_ds_ = nullptr;
    FreeImage(it->second.img);
    if (it->second.fb) FreeImage(*it->second.fb);
    if (it->second.colour) FreeImage(*it->second.colour);
    targets_.erase(it);
}

Target* DekoBackend::EnsureTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint32_t data = mem::VirtualFromPhysical(s.data), gw, gh;
    SurfaceSize(s, gw, gh);
    uint64_t key = SizedTargetKey(data, depth, gw, gh);
    target_used_[data] = frame_;
    auto it = targets_.find(key);
    if (it != targets_.end() && it->second.gw == gw && it->second.gh == gh) return &it->second;
    if (it != targets_.end()) ReleaseTarget(it);
    if (!gw || !gh || gw > 4096 || gh > 4096) return nullptr;
    Target t;
    t.depth = depth;
    t.gw = gw;
    t.gh = gh;
    bool up = ScaleTarget(gw, gh);
    if (!CreateImage(t.img, DkImageType_2D, depth ? DkImageFormat_Z24S8 : DkImageFormat_BGRA8_Unorm, up ? HostW(gw) : gw, up ? HostH(gh) : gh, 1, 1,
                     DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | rt_compress_))
        return nullptr;
    t.data = data;
    t.bytes = depth ? gw * gh * 4 : GuestPitch(gw) * gh;
    // only where the rows are unpadded (16 pixels or wider), so Changed's row compare covers the same bytes
    TextureDesc sd;
    t.swizzled = !depth && gw * 4 == GuestPitch(gw) && DescribeSurface(s, sd) && !sd.linear && Format(sd.format).bits == 32;
    t.epoch = DirtyEpoch(data);
    t.sig = MemSig(data, t.bytes);
    Target& ref = targets_[key] = std::move(t);
    // a new target starts cleared, as the D3D12 backend's do
    BindRenderTargets(depth ? nullptr : &ref, depth ? &ref : nullptr);
    DkScissor sc{0, 0, ref.img.w, ref.img.h};
    ++draw_epoch_;  // target initialization changes dynamic scissor state
    dkCmdBufSetScissors(cmd_, 0, &sc, 1);
    if (depth) dkCmdBufClearDepthStencil(cmd_, true, 1.0f, 0xFF, 0);
    else dkCmdBufClearColorFloat(cmd_, 0, DkColorMask_RGBA, 0, 0, 0, 0);
    list_work_ = true;
    return &ref;
}

void DekoBackend::BindRenderTargets(Target* rt, Target* ds) {
    if (rt) Drawn(*rt);
    if (ds) Drawn(*ds);
    if (rt) Hazard(rt->img, Access::Render);
    if (ds) Hazard(ds->img, Access::Render);
    if (rt == bound_rt_ && ds == bound_ds_) return;
    DkImageView cv, dv;
    if (rt) ImageView(rt->img, cv);
    if (ds) dkImageViewDefaults(&dv, &ds->img.image);
    const DkImageView* colors[1] = {&cv};
    dkCmdBufBindRenderTargets(cmd_, colors, rt ? 1 : 0, ds ? &dv : nullptr);
    // the pass label: the colour target's guest size (else the depth target's), host scaled, depth bound
    const Target* lt = rt ? rt : ds;
    Mark(uint64_t(lt->gw) << 32 | uint64_t(lt->gh) << 16 | (lt->img.w != lt->gw ? 4 : 0) | (ds ? 2 : 0) | (rt ? 0 : 8));
    bound_rt_ = rt;
    bound_ds_ = ds;
}

// CPU pixels of a colour surface into its target
void DekoBackend::UploadTarget(Target& t, const Surface& s) {
    TextureDesc d;
    if (!Describe(s.header, d) || Format(d.format).depth || d.width != t.gw || d.height != t.gh) return;
    if (diag_) LOG_FIRST(200, "deko3d: CPU pixels over target %08X (%ux%u) at frame %llu", t.data, t.gw, t.gh, (unsigned long long)frame_);
    std::vector<uint8_t> px;
    uint32_t pitch;
    DecodeLevel(d, 0, 0, static_cast<const uint8_t*>(kernel::HostPtr(d.data)), nullptr, px, pitch);
    if (bound_rt_ == &t) bound_rt_ = nullptr, bound_ds_ = nullptr;
    Drawn(t);
    if (t.img.w == t.gw && t.img.h == t.gh) {
        UploadPixels(t.img, 0, 0, px.data(), pitch, t.gw, t.gh, 1, t.gw * 4, t.gh);
    } else if (Img* st = Staging(t.gw, t.gh)) {
        // guest pixels into the staging image, then stretched over the target by the 2D engine
        UploadPixels(*st, 0, 0, px.data(), pitch, t.gw, t.gh, 1, t.gw * 4, t.gh);
        Hazard(*st, Access::CopyRead);
        Hazard(t.img, Access::CopyWrite);
        DkImageView sv, dv;
        ImageView(*st, sv);
        ImageView(t.img, dv);
        DkImageRect sr{0, 0, 0, t.gw, t.gh, 1}, dr{0, 0, 0, AW(t), AH(t), 1};
        dkCmdBufBlitImage(cmd_, &sv, &sr, &dv, &dr, DkBlitFlag_FilterLinear, 0);
    }
    t.epoch = DirtyEpoch(t.data);
    t.sig = MemSig(t.data, t.bytes);
}

bool DekoBackend::BindTargets(const State& s) {
    Target* rt = EnsureTarget(s.rt, false);
    Target* ds = s.rs[kRsZEnable] || s.rs[kRsStencilEnable] ? EnsureTarget(s.zs, true) : nullptr;
    if (rt && ds && (rt->gw != ds->gw || rt->gh != ds->gh)) ds = nullptr;
    if (!rt && !ds) return false;
    if (rt && LatchCpuWrite(*rt)) UploadTarget(*rt, s.rt);
    if (rt) rt->drawn = true;
    if (ds) DepthDrawn(*ds);
    BindRenderTargets(rt, ds);
    draw_rt_ = rt, draw_ds_ = ds;
    return true;
}

// long unused: the title freed it and other data is at this address now
bool DekoBackend::TargetStale(uint32_t data) const {
    auto it = target_used_.find(data);
    uint64_t used = it == target_used_.end() ? 0 : it->second;
    return frame_ - used > kStaleFrames;
}

// a copy of the target's pixels, rows packed BGRA at its guest size, into m, recorded
bool DekoBackend::ReadTargetInto(Target& t, const Mem& m) {
    Img* src = &t.img;
    if (t.img.w != t.gw || t.img.h != t.gh) {
        // shrunk to guest size by the 2D engine first
        Img* st = Staging(t.gw, t.gh);
        if (!st) return false;
        Hazard(t.img, Access::CopyRead);
        Hazard(*st, Access::CopyWrite);
        DkImageView sv, dv;
        ImageView(t.img, sv);
        ImageView(*st, dv);
        DkImageRect sr{0, 0, 0, AW(t), AH(t), 1}, dr{0, 0, 0, t.gw, t.gh, 1};
        dkCmdBufBlitImage(cmd_, &sv, &sr, &dv, &dr, DkBlitFlag_FilterLinear, 0);
        src = st;
    }
    Hazard(*src, Access::CopyRead);
    DkImageView v;
    ImageView(*src, v);
    DkImageRect r{0, 0, 0, t.gw, t.gh, 1};
    DkCopyBuf cb{m.gpu, 0, 0};
    dkCmdBufCopyImageToBuffer(cmd_, &v, &r, &cb, 0);
    list_work_ = true;
    return true;
}

// the target's pixels, rows packed BGRA; waits for the GPU
bool DekoBackend::ReadTarget(Target& t, std::vector<uint8_t>& px) {
    uint32_t bytes = t.gw * t.gh * 4;
    Mem m;
    if (!read_heap_.Alloc(bytes, 256, m)) return false;
    if (!ReadTargetInto(t, m)) {
        read_heap_.Free(m);
        return false;
    }
    Submit(true);
    armDCacheFlush(m.cpu, bytes);
    px.assign(m.cpu, m.cpu + bytes);
    read_heap_.Free(m);
    return true;
}

Img* DekoBackend::Staging(uint32_t w, uint32_t h) {
    Img& img = staging_[uint64_t(w) << 32 | h];
    if (!img.live() && !CreateImage(img, DkImageType_2D, DkImageFormat_BGRA8_Unorm, w, h, 1, 1, DkImageFlags_Usage2DEngine)) {
        staging_.erase(uint64_t(w) << 32 | h);
        return nullptr;
    }
    return &img;
}

// --- shaders ---

void DekoBackend::EnsureShaders(const State& s, const Assembled& a, DrawShaders& sh) {
    if (last_vs_.shader && last_vs_key_ == sh.vkey) {
        sh.vs = last_vs_.shader;
        sh.unit_w = last_vs_.unit_w;
        sh.vc_blocks = last_vs_.vc_blocks;
        return;
    }
    auto vit = vshaders_.find(sh.vkey);
    if (vit != vshaders_.end()) {
        sh.vs = vit->second.shader;
        sh.unit_w = vit->second.unit_w;
        sh.vc_blocks = vit->second.vc_blocks;
    } else {
        auto t = StatsStart();
        ShaderCache::Result r;
        auto pv = vpending_.find(sh.vkey);
        if (pv != vpending_.end()) {
            r = shaders_.Resume(pv->second, Defer(s, sh));
        } else {
            std::string src = sh.prog ? dk::VertexProgramGlsl(s.vs->program, a.regs, a.decode, sh.quad)
                                      : dk::FixedVertexGlsl(a.regs, a.pretransformed, a.decode, sh.fk, sh.quad);
            r = shaders_.Request(ShaderCache::kVertex, src, Defer(s, sh));
        }
        if (stats_) perf_.compile += Ms(t);
        if (r.blocked && shaders_.Async()) {
            if (passes_) async_.sync_ms += Ms(t);
            sh.blocked = true;
        }
        if (r.pending) {
            vpending_[sh.vkey] = r.hash;
            sh.vs_pending = true;
            return;
        }
        if (pv != vpending_.end()) vpending_.erase(pv);
        sh.vs = r.shader;
        if (sh.prog) {
            sh.unit_w = dk::UnitTextureW(s.vs->program);
            sh.vc_blocks = dk::VertexConstantBlocks(s.vs->program);
        }
        vshaders_[sh.vkey] = {sh.vs, sh.unit_w, sh.vc_blocks};
        if (stats_) perf_.compiles++;
    }
    last_vs_key_ = sh.vkey;
    last_vs_ = {sh.vs, sh.unit_w, sh.vc_blocks};
}

// a base pass (depth tested and written, not EQUAL) left out while its shader compiles: its later passes (EQUAL) are
// left out too (Draw)
void DekoBackend::SkipCompiling(const State& s) {
    if (passes_) async_.skipped++;
    const bool tested = draw_ds_ && s.rs[kRsZEnable];
    if (tested && Simple(s, kMZFunc) != 0x202 && Simple(s, kMZWriteEnable)) base_skipped_ = draw_rt_, base_frame_ = frame_;
}

const char* const kKeepReasons[6] = {"occlusion query", "stencil writes", "no colour writes", "no colour target", "kept colour target",
                                     "kept depth target"};

// the draws that never go without their shaders: anything a skip would leave wrong past the frame, or that later
// passes of this frame read back as more than a missing object
const char* DekoBackend::KeepReason(const State& s) const {
    // the title reads the samples counted (visibility, lens flares): a skipped draw would report none
    if (s.simple[kMCountEnable >> 2]) return kKeepReasons[0];
    // stencil passes (shadow volumes, masks): what they write decides which pixels later draws touch. A draw that
    // only tests the stencil (every op KEEP, or nothing written) leaves it as it was
    if (draw_ds_ && s.rs[kRsStencilEnable] && uint8_t(Simple(s, kMStencilWriteMask)) &&
        (StencilOp(s.rs[kRsStencilFail]) != DkStencilOp_Keep || StencilOp(Simple(s, kMStencilZFail)) != DkStencilOp_Keep ||
         StencilOp(Simple(s, kMStencilPass)) != DkStencilOp_Keep))
        return kKeepReasons[1];
    // depth only or alpha only: the depth an EQUAL multipass tests against, the destination alpha a light pass
    // blends by; the light passes would draw over what their base laid down wrongly
    if (!(Simple(s, kMColorWriteEnable) & 0x00010101)) return kKeepReasons[2];
    if (!draw_rt_) return kKeepReasons[3];
    // a target not cleared whole every frame keeps what is drawn into it: render to texture, feedback, the glow
    // chain's persistence, once drawn textures, so a missing draw would stay in it
    if (!Fresh(draw_rt_)) return kKeepReasons[4];
    if (draw_ds_ && !Fresh(draw_ds_)) return kKeepReasons[5];
    return nullptr;
}

// --- textures ---

const Img* DekoBackend::BindGuestTexture(const State& s, int i, const TextureDesc& d, const FormatInfo& fi, Stage& st) {
    // a P8 texture's palette: its colours (256, fewer by the size code in the top two bits) are part of its key
    const uint32_t* colours = nullptr;
    uint32_t pal_va = 0;
    uint64_t pal_hash = 0;
    if (d.format == 0x0B && s.palettes[size_t(i)]) {  // D3DFMT_P8
        uint32_t header = s.palettes[size_t(i)];
        pal_va = mem::VirtualFromPhysical(kernel::R32(header + 4));
        size_t bytes = (256u >> (kernel::R32(header) >> 30)) * 4;
        auto& snapshot = palettes_[size_t(i)];
        const void* src = kernel::HostPtr(pal_va);
        if (snapshot.bytes != bytes || std::memcmp(snapshot.colours, src, bytes)) {
            if (bytes < snapshot.bytes) std::memset(snapshot.colours, 0, sizeof(snapshot.colours));
            std::memcpy(snapshot.colours, src, bytes);
            snapshot.bytes = bytes;
            snapshot.hash = Hash(snapshot.colours, sizeof(snapshot.colours));
        }
        colours = snapshot.colours;
        pal_hash = snapshot.hash;
    }
    uint64_t key = uint64_t(pal_va) << 32 | d.data;
    Tex& tx = textures_[key];
    bool same = tx.img.live() && tx.d.format == d.format && tx.d.width == d.width && tx.d.height == d.height &&
                tx.d.depth == d.depth && tx.d.levels == d.levels && tx.d.cube == d.cube && tx.d.pitch == d.pitch;
    if (!same) {
        FreeImage(tx.img);
        tx = Tex{};
        tx.d = d;
        DkImageFormat fmt = HostImageFormat(fi.host);
        uint32_t w = d.width, h = d.height;
        tx.levels = d.levels;
        if (fi.compressed && ((w & 3) || (h & 3))) {
            w = (w + 3) & ~3u;
            h = (h + 3) & ~3u;
            tx.levels = 1;
        }
        DkImageType type = d.cube ? DkImageType_Cubemap : d.depth > 1 ? DkImageType_3D : DkImageType_2D;
        if (!CreateImage(tx.img, type, fmt, w, h, d.depth, tx.levels, type == DkImageType_3D ? 0 : DkImageFlags_Usage2DEngine)) {
            textures_.erase(key);
            return nullptr;
        }
    }
    // cheap change check once per frame: lock epochs plus a sample of the bytes
    if (tx.frame != frame_ + 1 || !same || tx.palette != pal_hash) {
        tx.frame = frame_ + 1;
        tx.palette = pal_hash;
        uint64_t sig = MemSig(d.data, TotalSize(d)) ^ DirtyEpoch(d.data) ^ pal_hash;
        if (sig != tx.sig || !same) {
            auto t = StatsStart();
            tx.sig = sig;
            const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
            std::vector<uint8_t> px;
            for (uint32_t f = 0; f < (d.cube ? 6u : 1u); f++)
                for (uint32_t l = 0; l < tx.levels; l++) {
                    uint32_t pitch;
                    DecodeLevel(d, l, f, p, pal_va ? colours : nullptr, px, pitch);
                    uint32_t lw = std::max(1u, tx.img.w >> l), lh = std::max(1u, tx.img.h >> l);
                    uint32_t ld = d.depth > 1 ? std::max(1u, d.depth >> l) : 1;
                    uint32_t rows = fi.compressed ? (lh + 3) / 4 : lh;
                    uint32_t row_bytes = fi.compressed ? (lw + 3) / 4 * (fi.host == Host::BC1 ? 8 : 16)
                                                       : lw * (fi.host == Host::R16Unorm ? 2 : 4);
                    if (!pitch || px.size() < size_t(pitch) * rows * ld) {
                        if (diag_) census_.decode_fail++;
                        LOG_FIRST(8, "deko3d: texture %08X format %02X %ux%u level %u not decoded", d.data, d.format, d.width, d.height, l);
                        // zeros rather than what the memory held before (the emulators give zeros, the console not)
                        if (!pitch) pitch = row_bytes;
                        px.assign(size_t(pitch) * rows * ld, 0);
                    }
                    UploadPixels(tx.img, l, f, px.data(), pitch, lw, lh, ld, std::min(row_bytes, pitch), rows);
                }
            if (stats_) {
                perf_.texup += Ms(t);
                perf_.texups++;
            }
        }
    }
    if (fi.depth) st.info[i].shadow = ShadowDepthKind(d.format);
    return &tx.img;
}

// sampled false: the stage's description and key as for a sampled one, its image left the dummy
void DekoBackend::BindTexture(const State& s, int i, Stage& st, bool sampled) {
    TexInfo& info = st.info[i];
    info = {};
    st.img[i] = nullptr;
    st.rt[i] = false;
    st.has[i] = false;
    st.kx[i] = st.ky[i] = st.fx[i] = st.fy[i] = 1;
    TextureDesc& d = st.desc[i];
    if (!s.textures[size_t(i)]) return;
    if (!Describe(s.textures[size_t(i)], d)) {
        if (diag_) census_.no_desc++;
        return;
    }
    st.has[i] = true;
    const FormatInfo& fi = Format(d.format);
    if (diag_ && (fi.host == Host::None || !fi.bits)) {
        census_.bad_fmt++;
        for (uint32_t& f : census_.bad_formats)
            if (!f || f == d.format + 1) {
                f = d.format + 1;
                break;
            }
    }
    info.kind = TextureKind(d);
    info.rect = d.linear;
    if (diag_ && info.kind == kTex3D)
        LOG_FIRST(16, "deko3d: volume texture %08X header %08X (format word %08X) %ux%ux%u format %02X levels %u linear %d, stage %d",
                  d.data, s.textures[size_t(i)], kernel::R32(s.textures[size_t(i)] + 12), d.width, d.height, d.depth, d.format,
                  d.levels, int(d.linear), i);
    // rendered by the GPU: sample the target itself; DXT data loaded over a target's memory is not it
    auto tit = targets_.find(SizedTargetKey(d.data, fi.depth, d.width, d.height));
    // a 32 bit colour format over a depth target's memory, the console reading the depth and stencil bytes (Chaos
    // Theory's goggles sample their bound depth buffer as A8R8G8B8): the draw samples them converted, rather than a
    // colour target of the same memory from before
    if (!fi.depth && !fi.compressed && fi.bits == 32 && !d.cube && d.depth == 1) {
        auto zit = targets_.find(SizedTargetKey(d.data, true, d.width, d.height));
        static const bool depth_first = [] {
            const char* e = std::getenv("CT_DIAG_DEPTH_FIRST");
            return e && *e == '1';
        }();
        // unless the CPU has rewritten that memory since: the draw then samples the memory. Chaos Theory's loading
        // screen puts the last frame it read back there, over the depth buffer it no longer needs, and its film
        // texture shares the depth buffer's memory (the Bink films the menus and the mission loading show,
        // src/game/bink.cpp), its pictures written through the title's own lock, which need not reach the D3D
        // library: the memory itself is compared
        if (zit != targets_.end() && &zit->second != bound_ds_ && !zit->second.cpu) {
            Target& z = zit->second;
            if (MemSig(z.data, z.bytes) != z.sig) {
                z.cpu = true;
                LOG_FIRST(4, "deko3d: depth %08X rewritten by the CPU, sampled from memory", z.data);
            }
        }
        if (zit != targets_.end() && !zit->second.cpu && (tit == targets_.end() || &zit->second == bound_ds_ || depth_first)) {
            Target& z = zit->second;
            Img* c = sampled ? DepthAsColour(z) : nullptr;
            if (c || !sampled) {
                st.rt[i] = true;
                info.kind = kTex2D;
                st.kx[i] = float(AW(z)) / float(z.gw);
                st.ky[i] = float(AH(z)) / float(z.gh);
                st.fx[i] = float(AW(z)) / float(z.img.w);
                st.fy[i] = float(AH(z)) / float(z.img.h);
                if (st.fx[i] < 1.0f || st.fy[i] < 1.0f) info.flags |= dk::kTexPart;
                st.hw[i] = float(z.img.w);
                st.hh[i] = float(z.img.h);
                st.wide[i] = 0;
                st.img[i] = c;
                return;
            }
        }
    }
    if (tit != targets_.end() && !d.cube && d.depth == 1 && !fi.compressed) {
        Target& t = tit->second;
        if (&t == bound_ds_) return;
        st.rt[i] = true;
        if (sampled && !t.depth && LatchCpuWrite(t)) {
            Surface su;
            su.header = s.textures[size_t(i)];
            UploadTarget(t, su);
        }
        info.kind = kTex2D;
        if (t.depth) info.shadow = ShadowDepthKind(d.format);
        // a pass shrinking an upscaled target averages each tap over a box of console texels, else its taps skip
        // host texels and the glow ghosts (the D3D12 backend's kTexWide, src/d3d/d3d12.cpp)
        constexpr float kUpscaledMin = 1.01f;
        st.kx[i] = float(AW(t)) / float(t.gw);
        st.ky[i] = float(AH(t)) / float(t.gh);
        st.fx[i] = float(AW(t)) / float(t.img.w);
        st.fy[i] = float(AH(t)) / float(t.img.h);
        if (st.fx[i] < 1.0f || st.fy[i] < 1.0f) info.flags |= dk::kTexPart;
        st.hw[i] = float(t.img.w);
        st.hh[i] = float(t.img.h);
        float k = std::max(st.kx[i], st.ky[i]);
        Target* rt = bound_rt_;
        bool blur = rt && t.gw < guest_w_ && rt->gw < guest_w_;
        st.wide[i] = 0;
        if (!t.depth && k > kUpscaledMin && rt && rt != &t && (blur || t.gw > rt->gw || t.gh > rt->gh)) {
            st.wide[i] = k;
            st.blur[i] = blur;
            info.flags |= kTexWide;
            if (uint32_t n = WideTaps(st, i); glow_fast_ >= 1 && n <= 8)
                info.flags |= dk::kTexTaps | uint8_t((n - 1) << dk::kTexTapsShift);
        }
        if (!sampled) return;
        if (&t == bound_rt_) {
            // the console reads the pixels it is about to overwrite: the draw samples a copy
            if (!t.fb) {
                t.fb = std::make_unique<Img>();
                uint32_t flags = DkImageFlags_Usage2DEngine | (FbDrawn() ? DkImageFlags_UsageRender : 0);
#ifdef CT_IMAGE_SC3
                // The scene copy benefits from the same lossless compression as its source.
                // Keep the small glow copies uncompressed, as measured on the Lite.
                if (FbDrawn() && t.img.fmt == DkImageFormat_BGRA8_Unorm && t.img.w == 1280 && t.img.h == 720)
                    flags |= rt_compress_;
#endif
                if (!CreateImage(*t.fb, DkImageType_2D, t.img.fmt, t.img.w, t.img.h, 1, 1, flags)) {
                    t.fb.reset();
                    return;
                }
            }
            if (FbDrawn() && FeedbackDraw(t)) {
                if (diag_) {
                    census_.fb_copies++;
                    census_.fb_mb += AW(t) * AH(t) * 4 / 1048576.0;
                }
                st.img[i] = t.fb.get();
                return;
            }
            Hazard(t.img, Access::CopyRead);
            Hazard(*t.fb, Access::CopyWrite);
            DkImageView sv, dv;
            ImageView(t.img, sv);
            ImageView(*t.fb, dv);
            DkImageRect r{0, 0, 0, AW(t), AH(t), 1};
            // the 2D engine: dkCmdBufCopyImage goes through the copy engine, slow on block linear images (the pass
            // holding this copy and two full screen draws measured 5 ms at 720p on the OLED)
            dkCmdBufBlitImage(cmd_, &sv, &r, &dv, &r, DkBlitFlag_FilterNearest, 0);
            if (diag_) {
                census_.fb_copies++;
                census_.fb_mb += AW(t) * AH(t) * 4 / 1048576.0;
            }
            st.img[i] = t.fb.get();
            return;
        }
        st.img[i] = &t.img;
        return;
    }
    if (sampled) st.img[i] = BindGuestTexture(s, i, d, fi, st);
    else if (fi.depth) info.shadow = ShadowDepthKind(d.format);
}

// a 3 console texel box per tap keeps the console chain's glow width and brightness; a blur's taps are 7/6 texel apart,
// so each covers that much, a sample per host texel
constexpr float kGlowBoxTexels = 3.0f, kBlurTapTexels = 7.0f / 6;

uint32_t DekoBackend::WideTaps(const Stage& st, int i) const {
    float fw = st.blur[i] ? kBlurTapTexels : kGlowBoxTexels;
    float n = std::ceil(fw * st.wide[i] * (st.blur[i] ? 1.0f : 0.5f));
    if (glow_taps_) n = std::min(n, float(glow_taps_));
    return uint32_t(std::max(n, 1.0f));
}

// CT_GLOW_FAST=2: stages 1 to 3 reading what stage 0 reads, a kTexWide target through the same sampler state, may take
// stage 0's taps (dk::kTexShare): the shader compares the coordinates per pixel, so a stage offset by more than a
// fiftieth of a tap still fetches its own. Chaos Theory's first glow step samples the scene four times a few
// thousandths of a texel apart (offsets meant for normalized coordinates, given to a linear texture's texel ones)
void DekoBackend::ShareWideTaps(const State& s, Stage& st) const {
    if (!(st.info[0].flags & kTexWide) || !st.img[0]) return;
    // the sampler state a fetch at LOD 0 from a target (one level, no depth compare) depends on: the filters, the
    // address modes, the border colour, the anisotropy when asked for, and the LOD clamp and bias only where they could
    // choose between different minifying and magnifying filters
    auto same_sampler = [&](size_t i) {
        const auto& a = s.tss[i];
        const auto& b = s.tss[0];
        bool same = a[kTssAddressU] == b[kTssAddressU] && a[kTssAddressV] == b[kTssAddressV] &&
                    a[kTssMagFilter] == b[kTssMagFilter] && a[kTssMinFilter] == b[kTssMinFilter];
        if (a[kTssAddressU] == 4 || a[kTssAddressV] == 4) same = same && a[kTssBorderColor] == b[kTssBorderColor];  // D3DTADDRESS_BORDER
        if (a[kTssMinFilter] == 3 || a[kTssMagFilter] == 3) same = same && a[kTssMaxAnisotropy] == b[kTssMaxAnisotropy];
        if ((a[kTssMinFilter] >= 2) != (a[kTssMagFilter] >= 2))
            same = same && a[kTssMipLodBias] == b[kTssMipLodBias] && a[kTssMaxMipLevel] == b[kTssMaxMipLevel];
        return same;
    };
    for (int i = 1; i < 4; i++) {
        const TexInfo& a = st.info[i];
        const TexInfo& b = st.info[0];
        bool same = st.img[i] == st.img[0] && st.img[i]->levels == 1 && a.flags == b.flags && a.kind == b.kind && a.rect == b.rect &&
                    !a.shadow && !b.shadow && st.wide[i] == st.wide[0] && st.blur[i] == st.blur[0] &&
                    st.desc[i].width == st.desc[0].width && st.desc[i].height == st.desc[0].height && st.fx[i] == st.fx[0] &&
                    st.fy[i] == st.fy[0] && st.kx[i] == st.kx[0] && st.ky[i] == st.ky[0] && st.hw[i] == st.hw[0] &&
                    st.hh[i] == st.hh[0] && same_sampler(size_t(i));
        if (same) st.info[i].flags |= dk::kTexShare;
        if (diag_ && !same && (a.flags & kTexWide) && st.img[i] == st.img[0])
            LOG_FIRST(8, "deko3d: glow stage %d not shared with stage 0 (flags %02X/%02X, tss filters %u/%u %u/%u address %u/%u %u/%u)", i,
                      a.flags, b.flags, s.tss[size_t(i)][kTssMinFilter], s.tss[0][kTssMinFilter], s.tss[size_t(i)][kTssMagFilter],
                      s.tss[0][kTssMagFilter], s.tss[size_t(i)][kTssAddressU], s.tss[0][kTssAddressU], s.tss[size_t(i)][kTssAddressV],
                      s.tss[0][kTssAddressV]);
    }
}

// D3DTEXF: 1 point, 2 linear, 3 anisotropic
void DekoBackend::SetSamplersAndTextures(const State& s, const Assembled& a, const Stage& st) {
    // UnitTexcoords reads every vertex: only once a stage with an image of its own wraps (the dummy's address
    // mode shows nowhere)
    int unit = -1;
    std::array<DkResHandle, 4> handles;
    for (int i = 0; i < 4; i++) {
        const auto& t = s.tss[size_t(i)];
        if (unit < 0 && st.img[i] && (t[kTssAddressU] == 1 || t[kTssAddressV] == 1)) unit = UnitTexcoords(a);
        const bool clamp = unit > 0 && st.img[i];
        DkSampler sm;
        dkSamplerDefaults(&sm);
        uint32_t mag = t[kTssMagFilter], min = t[kTssMinFilter], mip = t[kTssMipFilter];
        sm.minFilter = min >= 2 ? DkFilter_Linear : DkFilter_Nearest;
        sm.magFilter = mag >= 2 ? DkFilter_Linear : DkFilter_Nearest;
        sm.mipFilter = mip == 2 ? DkMipFilter_Linear : mip == 1 ? DkMipFilter_Nearest : DkMipFilter_None;
        if (min == 3 || mag == 3) sm.maxAnisotropy = float(std::clamp<uint32_t>(t[kTssMaxAnisotropy], 1, 16));
        // Mipmapped linear textures filtered anisotropically,
        // the floors and walls seen at a slant stay sharp at 720p
        if (aniso_ > 1 && mip && min >= 2 && !st.rt[i]) sm.maxAnisotropy = std::max(sm.maxAnisotropy, float(aniso_));
        sm.wrapMode[0] = Address(clamp && t[kTssAddressU] == 1 ? 3 : t[kTssAddressU]);
        sm.wrapMode[1] = Address(clamp && t[kTssAddressV] == 1 ? 3 : t[kTssAddressV]);
        sm.wrapMode[2] = Address(t[kTssAddressW]);
        sm.lodBias = Bits(t[kTssMipLodBias]);
        sm.lodClampMin = float(t[kTssMaxMipLevel]);
        sm.lodClampMax = mip ? 1000.0f : sm.lodClampMin;
        float bc[4];
        Color(t[kTssBorderColor], bc);
        for (int c = 0; c < 4; c++) sm.borderColor[c].value_f = bc[c];
        if (st.info[i].shadow) {
            // the console tests texel OP r, deko3d tests r OP texel
            static const uint8_t swap[8] = {0, 4, 2, 6, 1, 5, 3, 7};
            sm.compareEnable = true;
            sm.compareOp = DkCompareOp(swap[Cmp(s.rs[kRsShadowFunc]) - 1] + 1);
            sm.mipFilter = DkMipFilter_None;
            sm.maxAnisotropy = 1.0f;
        }
        const Img* img = st.img[i];
        if (!img) img = &dummy_[st.info[i].kind];
        else Hazard(const_cast<Img&>(*img), Access::Sample);
        LastSampler& last = last_sampler_[i];
        uint32_t slot;
        if (last.epoch == sampler_epoch_ && !std::memcmp(&last.value, &sm, sizeof(sm))) {
            slot = last.slot;
            if (stats_) perf_.sampler_hits++;
        } else {
            slot = SamplerSlot(sm);
            last.value = sm;
            last.slot = slot;
            last.epoch = sampler_epoch_;
        }
        handles[i] = dkMakeTextureHandle(img->desc, slot);
    }
    if (descs_dirty_) {
        dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Descriptors);
        descs_dirty_ = false;
    }
    if (Changed(texture_cache_, handles)) dkCmdBufBindTextures(cmd_, DkStage_Fragment, 0, handles.data(), 4);
}

// --- draws ---

constexpr uint32_t kFillWireframe = 0x1B01;  // D3DFILL_WIREFRAME
constexpr uint32_t kCullCw = 0x900;          // D3DCULL_CW
constexpr float kDepth24Max = 16777215.0f;

void DekoBackend::SetPipelineState(const State& s, const Assembled& a) {
    // blend and colour writes
    DkColorState cs;
    dkColorStateDefaults(&cs);
    bool blend = Simple(s, kMBlendEnable) != 0;
    // CT_ALPHA_GUARD (or the debug menu's alpha-only RGB 0): an alpha-only draw blends its colour ZERO, ONE (ZERO, ZERO)
    const bool guard = (alpha_guard_ || alpha_zero_) && Simple(s, kMColorWriteEnable) == 0x01000000;
    const bool zero = guard && alpha_zero_;
    dkColorStateSetBlendEnable(&cs, 0, blend || guard);
    if (Changed(color_cache_, cs)) dkCmdBufBindColorState(cmd_, &cs);
    if (blend || guard) {
        DkBlendState bs;
        dkBlendStateDefaults(&bs);
        uint32_t src = Simple(s, kMSrcBlend), dst = Simple(s, kMDestBlend), op = Simple(s, kMBlendOp);
        dkBlendStateSetOps(&bs, guard ? DkBlendOp_Add : BlendOp(op), blend ? BlendOp(op) : DkBlendOp_Add);
        dkBlendStateSetFactors(&bs, guard ? DkBlendFactor_Zero : Blend(src, false),
                               zero ? DkBlendFactor_Zero : guard ? DkBlendFactor_One : Blend(dst, false),
                               blend ? Blend(src, true) : DkBlendFactor_One, blend ? Blend(dst, true) : DkBlendFactor_Zero);
        if (Changed(blend_cache_, bs)) dkCmdBufBindBlendState(cmd_, 0, &bs);
        float bf[4];
        Color(Simple(s, kMBlendColor), bf);
        if (Changed(blend_const_cache_, std::array<float, 4>{bf[0], bf[1], bf[2], bf[3]}))
            dkCmdBufSetBlendConst(cmd_, bf[0], bf[1], bf[2], bf[3]);
    }
    uint32_t cw = Simple(s, kMColorWriteEnable);
    // console ARGB bytes to RGBA bits
    uint32_t mask = ((cw >> 16) & 1) | ((cw >> 8) & 1) << 1 | (cw & 1) << 2 | ((cw >> 24) & 1) << 3;
    if (zero) mask = DkColorMask_RGBA;
    DkColorWriteState ws;
    dkColorWriteStateDefaults(&ws);
    dkColorWriteStateSetMask(&ws, 0, mask);
    if (Changed(write_cache_, ws)) dkCmdBufBindColorWriteState(cmd_, &ws);

    // depth and stencil
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    bool has_ds = bound_ds_ != nullptr;
    ds.depthTestEnable = has_ds && s.rs[kRsZEnable];
    ds.depthWriteEnable = ds.depthTestEnable && Simple(s, kMZWriteEnable);
    ds.depthCompareOp = Cmp(Simple(s, kMZFunc));
    ds.stencilTestEnable = has_ds && s.rs[kRsStencilEnable];
    if (ds.stencilTestEnable) {
        DkStencilOp fail = StencilOp(s.rs[kRsStencilFail]), zfail = StencilOp(Simple(s, kMStencilZFail)),
                    pass = StencilOp(Simple(s, kMStencilPass));
        DkCompareOp func = Cmp(Simple(s, kMStencilFunc));
        ds.stencilFrontFailOp = ds.stencilBackFailOp = fail;
        ds.stencilFrontDepthFailOp = ds.stencilBackDepthFailOp = zfail;
        ds.stencilFrontPassOp = ds.stencilBackPassOp = pass;
        ds.stencilFrontCompareOp = ds.stencilBackCompareOp = func;
        std::array<uint32_t, 3> stencil{uint8_t(Simple(s, kMStencilWriteMask)), uint8_t(Simple(s, kMStencilRef)),
                                        uint8_t(Simple(s, kMStencilMask))};
        if (Changed(stencil_cache_, stencil))
            dkCmdBufSetStencil(cmd_, DkFace_FrontAndBack, stencil[0], stencil[1], stencil[2]);
    }
    // zcull keeps one compare direction per depth buffer: a pass testing the other way over it (greater after less)
    // would cull by bounds kept for the first, so the cull starts over (deko9 never flips it, the title may). Checked
    // every draw, not only when the state changes: the same state may test another depth buffer than the last
    int dir = !ds.depthTestEnable ? 0
              : ds.depthCompareOp == DkCompareOp_Less || ds.depthCompareOp == DkCompareOp_Lequal ? 1
              : ds.depthCompareOp == DkCompareOp_Greater || ds.depthCompareOp == DkCompareOp_Gequal ? 2 : 0;
    if (dir && bound_ds_) {
        if (bound_ds_->zdir && bound_ds_->zdir != dir) {
            dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Zcull);
            if (diag_) census_.zcull_flips++;
        }
        bound_ds_->zdir = dir;
    }
    if (Changed(depth_cache_, ds)) dkCmdBufBindDepthStencilState(cmd_, &ds);

    // rasterizer: polygon offset in depth buffer units (24 bit), slope per pixel
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    uint32_t cull = s.rs[kRsCullMode];
    rs.cullMode = cull != 0 && a.topology == Topology::Triangles ? DkFace_Back : DkFace_None;
    rs.frontFace = cull == kCullCw ? DkFrontFace_CCW : DkFrontFace_CW;
    rs.polygonModeFront = rs.polygonModeBack = s.rs[kRsFillMode] == kFillWireframe ? DkPolygonMode_Line : DkPolygonMode_Fill;
    rs.provokingVertex = DkProvokingVertex_First;
    // without a depth test the console draws whatever depth a vertex has; the host would clip it at the near and far
    // planes (Burnout 3's full screen passes put the scene on the back buffer from outside them)
    rs.depthClampEnable = !s.rs[kRsZEnable];
    if (has_ds && a.topology == Topology::Triangles && Simple(s, kMSolidOffsetEnable)) {
        rs.depthBiasEnableMask = DkPolygonFlag_All;
        // the slope is per pixel, and an upscaled target's pixels are smaller
        std::array<float, 3> bias{std::round(Bits(Simple(s, kMDepthOffset)) * kDepth24Max / s.zscale), 0.0f,
            Bits(Simple(s, kMSlopeScale)) * std::max(float(AW(*bound_ds_)) / float(bound_ds_->gw), float(AH(*bound_ds_)) / float(bound_ds_->gh))};
        if (Changed(depth_bias_cache_, bias)) dkCmdBufSetDepthBias(cmd_, bias[0], bias[1], bias[2]);
    }
    if (Changed(raster_cache_, rs)) dkCmdBufBindRasterizerState(cmd_, &rs);
}

void DekoBackend::SetConstants(const State& s, const DrawShaders& sh, const Stage& st, uint32_t gw, uint32_t gh, bool points) {
    // the vertex constants and the draw constants go up only when they differ from the last draw's this frame
    static_assert(sizeof(last_vc_) == sizeof(s.vsc));
    static_assert(sizeof(s.vsc) == 192 * 16);
    const uint64_t blocks = all_constants_ ? dk::kAllVertexBlocks : sh.vc_blocks;
    dk::ChangedVertexRuns(last_vc_.data(), s.vsc.data(), blocks, consts_valid_, [&](uint32_t off, uint32_t n) {
        PushRun(vc_ubo_, last_vc_.data(), s.vsc.data(), off, n);
    });
    // The fixed-function transform and lighting tail is never read by
    // programmable or pretransformed vertices. Initialize both shadows in
    // full on the first draw so any later shader can compare against them.
    DrawConstants c;
    const size_t bytes = all_constants_ || sh.fixed_transform || !consts_valid_ ? sizeof(c) : offsetof(DrawConstants, wv);
    std::memset(&c, 0, bytes);
    c.surf[0] = float(gw);
    c.surf[1] = float(gh);
    c.surf[2] = 1.0f / s.zscale;
    c.surf[3] = points ? 1.0f : 0.0f;
    Color(s.rs[kRsFogColor], c.fog_color);
    c.misc[0] = float(Simple(s, kMAlphaRef) & 0xFF);
    c.misc[1] = Simple(s, kMAlphaTestEnable) ? float(Cmp(Simple(s, kMAlphaFunc)) - 1) : 7.0f;
    c.misc[2] = float(Cmp(s.rs[kRsShadowFunc]) - 1);
    c.misc[3] = s.rs[kRsSpecularEnable] ? 1.0f : 0.0f;
    // fog: table mode none under a vertex program makes oFog the blend factor, linear from 1 to 0
    if (s.rs[kRsFogEnable]) {
        if (sh.prog && s.rs[kRsFogTableMode] == 0) {
            c.fog[0] = 1.0f, c.fog[1] = 0.0f, c.fog[2] = 0.0f, c.fog[3] = 3.0f;
        } else {
            c.fog[0] = Bits(s.rs[kRsFogStart]);
            c.fog[1] = Bits(s.rs[kRsFogEnd]);
            c.fog[2] = Bits(s.rs[kRsFogDensity]);
            c.fog[3] = float(s.rs[kRsFogTableMode]);
        }
    }
    for (int i = 0; i < 8; i++) {
        Color(Simple(s, kMPsConstant0 + i * 4), c.pc[i * 2]);
        Color(Simple(s, kMPsConstant1 + i * 4), c.pc[i * 2 + 1]);
    }
    Color(Simple(s, kMPsFinalConstant0), c.pc[16]);
    Color(Simple(s, kMPsFinalConstant1), c.pc[17]);
    Color(s.rs[kRsTextureFactor], c.tfactor);
    for (int i = 0; i < 4; i++) {
        if (st.has[i]) {
            const TextureDesc& d = st.desc[i];
            c.texsize[i][0] = float(d.width);
            c.texsize[i][1] = float(d.height);
            // coordinates over the drawn part of a target (bumplum.zw multiplies them, nv2a_glsl)
            c.bumpl[i][2] = st.fx[i];
            c.bumpl[i][3] = st.fy[i];
            // the console samples pixels at integer positions, Maxwell half a pixel on: targets are read half a texel back
            if (st.rt[i]) {
                c.texsize[i][2] = -0.5f / (st.hw[i] ? st.hw[i] : float(d.width) * st.kx[i]);
                c.texsize[i][3] = -0.5f / (st.hh[i] ? st.hh[i] : float(d.height) * st.ky[i]);
            }
            // a box of taps per stage (WideTaps)
            if (st.wide[i] > 0) {
                float fw = st.blur[i] ? kBlurTapTexels : kGlowBoxTexels;
                float n = float(WideTaps(st, i));
                c.spread[i][0] = fw / (n * float(d.width)) * st.fx[i];
                c.spread[i][1] = fw / (n * float(d.height)) * st.fy[i];
                c.spread[i][2] = n;
            }
        }
        const auto& t = s.tss[size_t(i)];
        c.bump[i][0] = Bits(t[kTssBumpEnvMat00]);
        c.bump[i][1] = Bits(t[kTssBumpEnvMat01]);
        c.bump[i][2] = Bits(t[kTssBumpEnvMat10]);
        c.bump[i][3] = Bits(t[kTssBumpEnvMat11]);
        if (!st.has[i]) c.bumpl[i][2] = c.bumpl[i][3] = 1.0f;
        c.bumpl[i][0] = Bits(t[kTssBumpEnvLScale]);
        c.bumpl[i][1] = Bits(t[kTssBumpEnvLOffset]);
    }
    if (st.align_glow) AlignGlow(c.texsize[0], st.fx[0], st.fy[0], guest_w_, guest_h_);
    if (sh.fixed_transform) {
        float wv[16], wvp[16], full[16];
        MatMul(s.transforms[kTsWorld].data(), s.transforms[kTsView].data(), wv);
        MatMul(wv, s.transforms[kTsProjection].data(), wvp);
        const auto& v = s.viewport;
        float sx = float(v.w) / gw, sy = float(v.h) / gh;
        float ox = (2.0f * v.x + v.w) / gw - 1, oy = 1 - (2.0f * v.y + v.h) / gh;
        float vpm[16] = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, v.max_z - v.min_z, 0, ox, oy, v.min_z, 1};
        MatMul(wvp, vpm, full);
        Transpose(full, c.wvp);
        Transpose(wv, c.wv);
        float n[16] = {};
        InverseTranspose3x3(wv, n);
        Transpose(n, c.wvn);
        for (int t = 0; t < 4; t++) Transpose(s.transforms[kTsTexture0 + size_t(t)].data(), c.tm[t]);
        std::memcpy(c.mat, s.material.data(), sizeof(float) * 16);
        c.mat[4][0] = s.material[16];
        Color(s.rs[kRsAmbient], c.amb);
        const float* vm = s.transforms[kTsView].data();
        for (int i = 0; i < 8; i++)
            if ((sh.fk.types >> (i * 2)) & 3) LightToView(s.lights[size_t(i)], vm, c.lt[i]);
    }
    dk::ChangedConstantRuns(&last_dc_, &c, bytes, consts_valid_, [&](uint32_t off, uint32_t n) {
        PushRun(dc_ubo_, &last_dc_, &c, off, n);
    });
    consts_valid_ = true;
}

void DekoBackend::PushRun(const Mem& ubo, void* shadow, const void* now, uint32_t off, uint32_t n) {
    const auto* src = static_cast<const uint8_t*>(now) + off;
    if (stats_) {
        ++perf_.constant_runs;
        perf_.constant_bytes += n;
    }
    dkCmdBufPushConstants(cmd_, ubo.gpu, ubo.size, off, n, src);
    std::memcpy(static_cast<uint8_t*>(shadow) + off, src, n);
    if (stats_) perf_.upload += n;
}

// the viewport covers the target, the guest viewport is in the shader; the scissor clips to it
void DekoBackend::SetViewportScissor(const State& s, uint32_t gw) {
    Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    float W = float(AW(*t)), H = float(AH(*t));
    DkViewport vp{0, 0, W, H, 0, 1};
    if (Changed(viewport_cache_, vp)) dkCmdBufSetViewports(cmd_, 0, &vp, 1);
    // guest pixels of the bound target to its host pixels
    float scx = W / float(t->gw), scy = H / float(t->gh);
    (void)gw;
    int x0 = int(s.viewport.x * scx), y0 = int(s.viewport.y * scy);
    int x1 = int((s.viewport.x + s.viewport.w) * scx), y1 = int((s.viewport.y + s.viewport.h) * scy);
    if (s.scissor_count) {
        x0 = std::max(x0, int(s.scissors[0] * scx));
        y0 = std::max(y0, int(s.scissors[1] * scy));
        x1 = std::min(x1, int(s.scissors[2] * scx));
        y1 = std::min(y1, int(s.scissors[3] * scy));
    }
    x0 = std::clamp(x0, 0, int(W)), x1 = std::clamp(x1, 0, int(W));
    y0 = std::clamp(y0, 0, int(H)), y1 = std::clamp(y1, 0, int(H));
    DkScissor sc_rect{uint32_t(x0), uint32_t(y0), uint32_t(std::max(x1 - x0, 0)), uint32_t(std::max(y1 - y0, 0))};
    if (Changed(scissor_cache_, sc_rect)) dkCmdBufSetScissors(cmd_, 0, &sc_rect, 1);
}

constexpr uint64_t kZcStableFrames = 3;
constexpr uint32_t kZcMinBytes = 512;  // smaller ranges are cheaper to copy than to track

// b drawn in place: its GPU address in guest RAM; false: copy it
bool DekoBackend::InPlace(const VertexBuffer& b, DkGpuAddr& gpu) {
    Census& c = census_;
    if (!b.va || b.bytes < kZcMinBytes || b.src < guest_ptr_ || b.src + b.bytes > guest_ptr_ + guest_size_) {
        if (diag_) c.zc_not_guest++;
        return false;
    }
    uint64_t off = uint64_t(b.src - guest_ptr_);
    if ((off & 3) || (b.stride & 3)) {
        if (diag_) c.zc_misaligned++;
        return false;
    }
    // sixteen 32 byte samples of the range with the lock epoch of its buffer: a rewrite shows in either
    uint64_t sig = 0x9E3779B97F4A7C15ull ^ b.bytes;
    for (uint32_t k = 0; k < 16; k++) sig = Sig(b.src + uint64_t(b.bytes - 32) * k / 15, 32, sig);
    uint64_t epoch = DirtyEpoch(b.va);
    ZcRange& z = zc_[off << 24 ^ b.bytes];
    if (z.seen != frame_ + 1) {
        z.seen = frame_ + 1;
        if (z.sig != sig || z.epoch != epoch || !z.since) {
            z.sig = sig, z.epoch = epoch, z.since = frame_ + 1;
        }
    } else if (z.sig != sig || z.epoch != epoch) {
        z.sig = sig, z.epoch = epoch, z.since = frame_ + 1;  // rewritten within the frame
    }
    if (frame_ + 1 - z.since < kZcStableFrames) {
        if (diag_) c.zc_dynamic++;
        return false;
    }
    // every frame that draws it, the CPU's cached bytes out to memory before the GPU reads them (the title may rewrite
    // it any time, through a NOOVERWRITE lock or a kept pointer, which no epoch shows), and once a frame the GPU's L2
    // told to read memory again; the title's fences and busy checks wait for the GPU (render_thread.cpp)
    if (z.cleaned != frame_ + 1) {
        dkMemBlockFlushCpuCache(guest_mem_, uint32_t(off), b.bytes);
        z.cleaned = frame_ + 1;
        if (diag_) c.zc_cleaned += b.bytes;
    }
    if (zc_l2_frame_ != frame_ + 1) {
        zc_l2_frame_ = frame_ + 1;
        zc_l2_ = true;
    }
    gpu = guest_gpu_ + off;
    in_place_va_[InPlaceSlot(b.va)].store(frame_ + 1, std::memory_order_release);
    in_place_any_[frame_ % 8].store(frame_ + 1, std::memory_order_release);
    return true;
}

void DekoBackend::DrawGeometry(const Assembled& a) {
    // attributes at their register's location; the registers between take a fixed value
    Attributes attributes{};
    auto* attribs = attributes.data.data();
    uint32_t n = 0;
    for (uint32_t r = 0; r < 16; r++) {
        if (!((a.regs >> r) & 1)) continue;
        while (n < r) {
            attribs[n] = DkVtxAttribState{};
            attribs[n].isFixed = 1;
            attribs[n].size = DkVtxAttribSize_1x32;
            attribs[n].type = DkVtxAttribType_Float;
            n++;
        }
        const VertexElement& e = a.elements[r];
        DkVtxAttribState at{};
        at.bufferId = e.buffer;
        at.offset = e.offset;
        if (!VertexFormat(e.format, at)) {
            LOG_FIRST(8, "deko3d: vertex format %u not mapped", e.format);
            if (diag_) census_.drop_vfmt++;
            return;
        }
        attribs[n++] = at;
    }
    attributes.count = n;
    if (Changed(attrib_cache_, attributes)) dkCmdBufBindVtxAttribState(cmd_, attribs, n);
    Buffers buffers{};
    auto* bufs = buffers.data.data();
    for (uint32_t i = 0; i < a.buffer_count; i++) bufs[i] = {a.buffers[i].stride, 0};
    buffers.count = a.buffer_count;
    if (Changed(buffer_cache_, buffers)) dkCmdBufBindVtxBufferState(cmd_, bufs, a.buffer_count);
    // each buffer bound alone: a multi-buffer bind can write past its command chunk (deko9_vtxbind.h)
    zc_l2_ = false;
    DkGpuAddr place[16];
    bool in_place[16];
    for (uint32_t i = 0; i < a.buffer_count; i++) in_place[i] = guest_mem_ && InPlace(a.buffers[i], place[i]);
    // an element at an offset Maxwell may not fetch from in place sends its buffer through the copy
    for (uint32_t r = 0; r < 16; r++)
        if ((a.regs >> r) & 1 && (a.elements[r].offset & 3)) in_place[a.elements[r].buffer] = false;
    if (zc_l2_) dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_L2Cache);
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        const VertexBuffer& b = a.buffers[i];
        if (in_place[i]) {
            if (diag_) census_.zc_bytes += b.bytes;
            dkCmdBufBindVtxBuffer(cmd_, i, place[i], b.bytes);
            continue;
        }
        if (diag_ && guest_mem_) census_.zc_copied += b.bytes;
        Span sp = Upload(b.bytes, 16);
        if (!sp.cpu) return;
        std::memcpy(sp.cpu, b.src, b.bytes);
        dkCmdBufBindVtxBuffer(cmd_, i, sp.gpu, b.bytes);
    }
    DkPrimitive prim = a.topology == Topology::Points  ? DkPrimitive_Points
                       : a.topology == Topology::Lines ? (a.strip ? DkPrimitive_LineStrip : DkPrimitive_Lines)
                                                       : (a.strip ? DkPrimitive_TriangleStrip : DkPrimitive_Triangles);
    if (a.index_count) {
        uint32_t ibytes = a.index_count * (a.index16 ? 2 : 4);
        Span ib = Upload(ibytes, 4);
        if (!ib.cpu) return;
        std::memcpy(ib.cpu, a.index_src, ibytes);
        dkCmdBufBindIdxBuffer(cmd_, a.index16 ? DkIdxFormat_Uint16 : DkIdxFormat_Uint32, ib.gpu);
        dkCmdBufDrawIndexed(cmd_, prim, a.index_count, 1, 0, a.base_vertex, 0);
    } else {
        dkCmdBufDraw(cmd_, prim, a.draw_count, 1, 0, 0);
    }
    list_work_ = true;
}

// The Xbox also copies depth through colour aliases. Keep the depth image current,
// as D3D12Backend::DepthCopy does, rather than drawing into a separate colour image.
bool DekoBackend::DepthCopy(const State& s) {
    TextureDesc d;
    if (!s.rt.header || !s.textures[0] || !Describe(s.textures[0], d) || Format(d.format).depth || d.cube || d.depth != 1)
        return false;
    uint32_t w, h;
    SurfaceSize(s.rt, w, h);
    auto di = targets_.find(SizedTargetKey(mem::VirtualFromPhysical(s.rt.data), true, w, h));
    auto si = targets_.find(SizedTargetKey(d.data, true, d.width, d.height));
    if (di == targets_.end() || si == targets_.end() || di == si) return false;
    Target& dst = di->second;
    Target& src = si->second;
    if (!depth_copy_ps_) depth_copy_ps_ = shaders_.Get(ShaderCache::kFragment, kDepthCopyPs);
    const DkShader* ps = depth_copy_ps_;
    if (!present_vs_ || !ps) return false;
    ++draw_epoch_;  // depth-copy pass overwrites shaders, textures, layouts and pipeline state
    Hazard(src.img, Access::Sample);
    BindRenderTargets(nullptr, &dst);
    const DkShader* stages[] = {present_vs_, ps};
    dkCmdBufBindShaders(cmd_, DkStageFlag_GraphicsMask, stages, 2);
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.wrapMode[0] = sampler.wrapMode[1] = sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
    DkResHandle handle = dkMakeTextureHandle(src.img.desc, SamplerSlot(sampler));
    if (descs_dirty_) {
        dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Descriptors);
        descs_dirty_ = false;
    }
    dkCmdBufBindTextures(cmd_, DkStage_Fragment, 0, &handle, 1);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = true;
    ds.depthCompareOp = DkCompareOp_Always;
    ds.stencilTestEnable = false;
    dkCmdBufBindDepthStencilState(cmd_, &ds);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(cmd_, &rs);
    float part[4] = {float(AW(src)) / src.img.w, float(AH(src)) / src.img.h, 0, 0};
    dkCmdBufPushConstants(cmd_, present_ubo_.gpu, present_ubo_.size, 0, sizeof(part), part);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, present_ubo_.gpu, present_ubo_.size);
    dkCmdBufBindVtxAttribState(cmd_, nullptr, 0);
    dkCmdBufBindVtxBufferState(cmd_, nullptr, 0);
    DkViewport vp{0, 0, float(AW(dst)), float(AH(dst)), 0, 1};
    DkScissor sc{0, 0, AW(dst), AH(dst)};
    dkCmdBufSetViewports(cmd_, 0, &vp, 1);
    dkCmdBufSetScissors(cmd_, 0, &sc, 1);
    dkCmdBufDraw(cmd_, DkPrimitive_Triangles, 3, 1, 0, 0);
    // zcull cannot follow depth a fragment shader writes (deko9's rule, burnout3's DepthCopy)
    dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Zcull);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, vc_ubo_.gpu, vc_ubo_.size);
    dst.drawn = true;
    list_work_ = true;
    LOG_FIRST(4, "deko3d: depth copied %08X to %08X", src.data, dst.data);
    return true;
}

// the depth target's bytes in a colour image, drawn now: the draw being set up samples it, then binds its own targets
Img* DekoBackend::DepthAsColour(Target& z) {
    // nothing drawn into the depth since its last conversion: that one again
    if (z.colour && z.colour_of == z.img.writes) {
        Hazard(*z.colour, Access::Sample);
        return z.colour.get();
    }
    if (!depth_colour_ps_) depth_colour_ps_ = shaders_.Get(ShaderCache::kFragment, kDepthAsColourPs);
    const DkShader* ps = depth_colour_ps_;
    if (!present_vs_ || !ps) return nullptr;
    if (!z.colour) {
        z.colour = std::make_unique<Img>();
        if (!CreateImage(*z.colour, DkImageType_2D, DkImageFormat_BGRA8_Unorm, z.img.w, z.img.h, 1, 1,
                         DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine)) {
            z.colour.reset();
            return nullptr;
        }
    }
    Img& c = *z.colour;
    ++draw_epoch_;  // the pass overwrites shaders, textures, layouts, targets and pipeline state
    Hazard(z.img, Access::Sample);
    Hazard(c, Access::Render);
    DkImageView cv;
    ImageView(c, cv);
    const DkImageView* colors[1] = {&cv};
    dkCmdBufBindRenderTargets(cmd_, colors, 1, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    const DkShader* stages[] = {present_vs_, ps};
    dkCmdBufBindShaders(cmd_, DkStageFlag_GraphicsMask, stages, 2);
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter = sampler.magFilter = DkFilter_Nearest;
    sampler.wrapMode[0] = sampler.wrapMode[1] = sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
    DkResHandle handle = dkMakeTextureHandle(z.img.desc, SamplerSlot(sampler));
    if (descs_dirty_) {
        dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Descriptors);
        descs_dirty_ = false;
    }
    dkCmdBufBindTextures(cmd_, DkStage_Fragment, 0, &handle, 1);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = false;
    ds.stencilTestEnable = false;
    dkCmdBufBindDepthStencilState(cmd_, &ds);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(cmd_, &rs);
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkCmdBufBindColorState(cmd_, &cs);
    DkColorWriteState ws;
    dkColorWriteStateDefaults(&ws);
    dkCmdBufBindColorWriteState(cmd_, &ws);
    float part[4] = {float(AW(z)) / z.img.w, float(AH(z)) / z.img.h, 0, 0};
    dkCmdBufPushConstants(cmd_, present_ubo_.gpu, present_ubo_.size, 0, sizeof(part), part);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, present_ubo_.gpu, present_ubo_.size);
    dkCmdBufBindVtxAttribState(cmd_, nullptr, 0);
    dkCmdBufBindVtxBufferState(cmd_, nullptr, 0);
    DkViewport vp{0, 0, float(AW(z)), float(AH(z)), 0, 1};
    DkScissor sc{0, 0, AW(z), AH(z)};
    dkCmdBufSetViewports(cmd_, 0, &vp, 1);
    dkCmdBufSetScissors(cmd_, 0, &sc, 1);
    dkCmdBufDraw(cmd_, DkPrimitive_Triangles, 3, 1, 0, 0);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, vc_ubo_.gpu, vc_ubo_.size);
    Hazard(c, Access::Sample);
    z.colour_of = z.img.writes;
    list_work_ = true;
    LOG_FIRST(4, "deko3d: depth %08X (%ux%u) sampled as colour", z.data, z.gw, z.gh);
    return &c;
}

// the feedback copy of t drawn by the 3D engine, its hazards with the draws around it then light ones; the draw being
// set up binds its own targets after
bool DekoBackend::FeedbackDraw(Target& t) {
    if (!fb_copy_ps_) fb_copy_ps_ = shaders_.Get(ShaderCache::kFragment, kFbCopyPs);
    if (!present_vs_ || !fb_copy_ps_) return false;
    Img& f = *t.fb;
    ++draw_epoch_;  // the pass overwrites shaders, textures, layouts, targets and pipeline state
    Hazard(t.img, Access::Sample);
    Hazard(f, Access::Render);
    DkImageView cv;
    ImageView(f, cv);
    const DkImageView* colors[1] = {&cv};
    dkCmdBufBindRenderTargets(cmd_, colors, 1, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    const DkShader* stages[] = {present_vs_, fb_copy_ps_};
    dkCmdBufBindShaders(cmd_, DkStageFlag_GraphicsMask, stages, 2);
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter = sampler.magFilter = DkFilter_Nearest;
    sampler.wrapMode[0] = sampler.wrapMode[1] = sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
    DkResHandle handle = dkMakeTextureHandle(t.img.desc, SamplerSlot(sampler));
    if (descs_dirty_) {
        dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Descriptors);
        descs_dirty_ = false;
    }
    dkCmdBufBindTextures(cmd_, DkStage_Fragment, 0, &handle, 1);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = false;
    ds.stencilTestEnable = false;
    dkCmdBufBindDepthStencilState(cmd_, &ds);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(cmd_, &rs);
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkCmdBufBindColorState(cmd_, &cs);
    DkColorWriteState ws;
    dkColorWriteStateDefaults(&ws);
    dkCmdBufBindColorWriteState(cmd_, &ws);
    float part[4] = {1, 1, 0, 0};
    dkCmdBufPushConstants(cmd_, present_ubo_.gpu, present_ubo_.size, 0, sizeof(part), part);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, present_ubo_.gpu, present_ubo_.size);
    dkCmdBufBindVtxAttribState(cmd_, nullptr, 0);
    dkCmdBufBindVtxBufferState(cmd_, nullptr, 0);
    DkViewport vp{0, 0, float(AW(t)), float(AH(t)), 0, 1};
    DkScissor sc{0, 0, AW(t), AH(t)};
    dkCmdBufSetViewports(cmd_, 0, &vp, 1);
    dkCmdBufSetScissors(cmd_, 0, &sc, 1);
    dkCmdBufDraw(cmd_, DkPrimitive_Triangles, 3, 1, 0, 0);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, vc_ubo_.gpu, vc_ubo_.size);
    list_work_ = true;
    return true;
}

void DekoBackend::Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) {
    auto t0 = StatsStart();
    if (menu_frame_) ++menu_draws_;
    if (stats_) perf_.draws++;
    // diagnostics: every draw of one frame in 600 with what became of it, the passes' order on the console
    const char* fate = "drawn";
    struct Trace {
        DekoBackend& b;
        const State& s;
        uint32_t prim, count;
        const char*& fate;
        ~Trace() {
            if (!b.diag_ || !b.Traced()) return;
            uint32_t tex[4] = {};
            for (int i = 0; i < 4; i++) {
                TextureDesc d;
                if (s.textures[size_t(i)] && Describe(s.textures[size_t(i)], d)) tex[i] = d.data;
            }
            LOGI("deko3d: trace rt %08X ds %08X prim %u count %u vs %08X z %u tex %08X %08X %08X %08X: %s",
                 s.rt.header ? mem::VirtualFromPhysical(s.rt.data) : 0, s.zs.header ? mem::VirtualFromPhysical(s.zs.data) : 0,
                 prim, count, s.vs_handle, s.rs[kRsZEnable], tex[0], tex[1], tex[2], tex[3], fate);
        }
    } trace{*this, s, prim, count, fate};
    if (DepthCopy(s)) {
        fate = "depth copy";
        return;
    }
    Assembled& a = asm_;
    bool assembled = Assemble(s, prim, start, count, indices, a);
    if (stats_) perf_.assemble += Ms(t0);
    if (!assembled) {
        if (diag_) census_.drop_asm++;
        fate = "not assembled";
        return;
    }
    // B8G8R8A8 elements go in as R8G8B8A8 and the shader swaps them back (dk::kDecodeBgra)
    for (int r = 0; r < 16; r++)
        if ((a.regs >> r) & 1 && a.elements[size_t(r)].format == 87 && !((a.decode >> (r * 4)) & 15))
            a.decode |= uint64_t(dk::kDecodeBgra) << (r * 4);
    if (!BindTargets(s)) {
        if (diag_) census_.drop_target++;
        fate = "no target";
        return;
    }
    // diagnostics: with the trace, the inputs of a draw's first vertex, its viewport, colour writes and c0..c3
    if (diag_ && Traced()) {
        static uint64_t described_frame = 0, described = 0;
        if (described_frame != frame_) described_frame = frame_, described = 0;
        // constants and inputs of the first draws only, and of every draw by CT_TRACE_VS=<vertex shader handle> (hex)
        static const uint32_t trace_vs = [] {
            const char* e = std::getenv("CT_TRACE_VS");
            return e ? uint32_t(std::strtoul(e, nullptr, 16)) : 0u;
        }();
        const bool full = described++ < 4 || (trace_vs && s.vs_handle == trace_vs);
        const auto& vp = s.viewport;
        LOGI("deko3d: trace vp %u,%u %ux%u z %.2f..%.2f cw %08X pretransformed %d regs %04X cull %u scissors %u %u,%u..%u,%u "
             "idx %u: %u %u %u %u %u %u",
             vp.x, vp.y, vp.w, vp.h, vp.min_z, vp.max_z, Simple(s, kMColorWriteEnable), int(a.pretransformed), a.regs,
             s.rs[kRsCullMode], s.scissor_count, s.scissors[0], s.scissors[1], s.scissors[2], s.scissors[3], a.index_count,
             a.index16 && a.index_src ? static_cast<const uint16_t*>(a.index_src)[0] : 0xFFFFu,
             a.index16 && a.index_src ? static_cast<const uint16_t*>(a.index_src)[1] : 0xFFFFu,
             a.index16 && a.index_src ? static_cast<const uint16_t*>(a.index_src)[2] : 0xFFFFu,
             a.index16 && a.index_src ? static_cast<const uint16_t*>(a.index_src)[3] : 0xFFFFu,
             a.index16 && a.index_src ? static_cast<const uint16_t*>(a.index_src)[4] : 0xFFFFu,
             a.index16 && a.index_src ? static_cast<const uint16_t*>(a.index_src)[5] : 0xFFFFu);
        LOGI("deko3d: trace surfaces rt header %08X data %08X format %08X | zs header %08X data %08X format %08X | t3 header %08X "
             "data %08X format %08X", s.rt.header, s.rt.data, s.rt.format, s.zs.header, s.zs.data, s.zs.format, s.textures[3],
             s.textures[3] ? kernel::R32(s.textures[3] + 4) : 0, s.textures[3] ? kernel::R32(s.textures[3] + 12) : 0);
        for (int ti = 0; ti < 2; ti++) {
            TextureDesc td;
            if (s.textures[size_t(ti)] && Describe(s.textures[size_t(ti)], td))
                LOGI("deko3d: trace t%d %08X %ux%ux%u format %02X levels %u linear %d palette %08X", ti, td.data, td.width,
                     td.height, td.depth, td.format, td.levels, int(td.linear), s.palettes[size_t(ti)]);
        }
        LOGI("deko3d: trace vsc c20 %g %g %g %g c22 %g %g %g %g c24 %g %g %g %g", s.vsc[116][0], s.vsc[116][1], s.vsc[116][2],
             s.vsc[116][3], s.vsc[118][0], s.vsc[118][1], s.vsc[118][2], s.vsc[118][3], s.vsc[120][0], s.vsc[120][1],
             s.vsc[120][2], s.vsc[120][3]);
        LOGI("deko3d: trace psc c0 %08X %08X %08X %08X c1 %08X %08X %08X %08X final %08X %08X", Simple(s, kMPsConstant0),
             Simple(s, kMPsConstant0 + 4), Simple(s, kMPsConstant0 + 8), Simple(s, kMPsConstant0 + 12), Simple(s, kMPsConstant1),
             Simple(s, kMPsConstant1 + 4), Simple(s, kMPsConstant1 + 8), Simple(s, kMPsConstant1 + 12),
             Simple(s, kMPsFinalConstant0), Simple(s, kMPsFinalConstant1));
        LOGI("deko3d: trace z %u func %X write %u | fog %u | blend %u %X/%X op %X | atest %u func %X ref %u | stencil %u",
             s.rs[kRsZEnable], Simple(s, kMZFunc), Simple(s, kMZWriteEnable), s.rs[kRsFogEnable], Simple(s, kMBlendEnable),
             Simple(s, kMSrcBlend), Simple(s, kMDestBlend), Simple(s, kMBlendOp), Simple(s, kMAlphaTestEnable), Simple(s, kMAlphaFunc),
             Simple(s, kMAlphaRef), s.rs[kRsStencilEnable]);
        for (int r = -96; r < 96 && full; r++) {
            const auto& c = s.vsc[size_t(96 + r)];
            if (c[0] || c[1] || c[2] || c[3]) LOGI("deko3d: trace c%d %g %g %g %g", r, c[0], c[1], c[2], c[3]);
        }
        static std::unordered_set<uint32_t> listed;
        if (s.vs && (s.vs_handle & 1) && listed.insert(s.vs_handle).second) {
            std::string g = dk::VertexProgramGlsl(s.vs->program, a.regs, a.decode, false);
            for (size_t p = 0, q; p < g.size(); p = q + 1) {
                q = g.find('\n', p);
                if (q == std::string::npos) q = g.size();
                LOGI("deko3d: trace glsl %08X | %s", s.vs_handle, g.substr(p, q - p).c_str());
            }
        }
        for (int r = 0; r < 16 && full; r++) {
            if (!(a.regs & (1u << r))) continue;
            const VertexElement& e = a.elements[size_t(r)];
            const VertexBuffer& vb = a.buffers[e.buffer];
            if (!vb.src || e.offset + 16u > vb.bytes) continue;
            uint32_t w[4];
            std::memcpy(w, vb.src + e.offset, sizeof(w));
            float f[4];
            std::memcpy(f, w, sizeof(f));
            LOGI("deko3d: trace v%d fmt %u buf %u+%u stride %u: %08X %08X %08X %08X (%g %g %g %g)", r, e.format, e.buffer,
                 e.offset, vb.stride, w[0], w[1], w[2], w[3], f[0], f[1], f[2], f[3]);
        }
    }

    DrawShaders sh;
    sh.prog = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    bool points = a.topology == Topology::Points;
    sh.quad = count <= kQuadVertices && !s.rs[kRsZEnable] && !points;
    sh.gs = sh.quad && a.topology == Topology::Triangles && quad_gs_;
    draw_quad_ = sh.quad;
    sh.fixed_transform = !sh.prog && !a.pretransformed;
    if (!sh.prog) sh.fk = MakeFixedKey(s);
    if (sh.prog && !s.vs->hash) s.vs->hash = Hash(s.vs->program.data(), s.vs->program.size() * 4) | 1;
    uint64_t seed = sh.prog ? s.vs->hash ^ a.regs : Hash(&s.vs_handle, 4, a.regs | kDeclarationSalt);
    sh.vkey = Hash(&a.decode, 8, seed);
    if (!sh.prog && a.pretransformed) sh.vkey ^= kPretransformedSalt;
    if (sh.quad) sh.vkey ^= kQuadSalt;
    if (!sh.prog) sh.vkey = Hash(&sh.fk, sizeof(sh.fk), sh.vkey);
    sh.vkey ^= rcp_salt_;
    EnsureShaders(s, a, sh);
    // a vertex shader still compiling: left out before its textures are bound (uploads, feedback copies)
    if (sh.vs_pending) {
        SkipCompiling(s);
        fate = "shader compiling";
        return;
    }

    Stage st;
    auto tb = StatsStart();
    const uint32_t sampled = skip_unused_ ? SampledStages(s) : 0xF;
    for (int i = 0; i < 4; i++) BindTexture(s, i, st, (sampled >> i) & 1);
    if (glow_fast_ >= 2) ShareWideTaps(s, st);
    if (stats_) perf_.bind += Ms(tb);
    // a feedback copy, an upload or a depth conversion may have changed the binding: the same targets again (the
    // textures neither make nor free any)
    BindRenderTargets(draw_rt_, draw_ds_);
    PixelKey pk = MakePixelKey(s, st.info);
    st.align_glow = IsGlowComposite(s, pk, st.desc[0], prim, count, bound_rt_ ? bound_rt_->gw : 0,
        bound_rt_ ? bound_rt_->gh : 0, guest_w_, guest_h_, st.rt[0]);
    if (menu_skip_ && MenuSkip(s, st)) {
        fate = "menu skip";
        return;
    }
    pk.quad = sh.quad && !sh.gs;
    if (pk.programmable && !pk.quad) {
        for (unsigned i = 0; i < 4; ++i) {
            // The geometry shader extrapolates with weights summing to
            // one, preserving a constant W. Keep all target UV corrections.
            if (sh.gs) {
                dk::SpecializeTexture(pk, i, (sh.unit_w >> i) & 1, false, false);
                continue;
            }
            // SetConstants applies half-texel offsets to targets, and a
            // separate correction to the glow composite's first stage.
            bool plain = st.img[i] && !st.rt[i] && !(i == 0 && st.align_glow);
            bool unorm = false;
            if (plain) {
                switch (st.img[i]->fmt) {
                    case DkImageFormat_RGBA_BC1:
                    case DkImageFormat_RGBA_BC2:
                    case DkImageFormat_RGBA_BC3:
                    case DkImageFormat_BGRA8_Unorm:
                    case DkImageFormat_RGBA8_Unorm: unorm = true; break;
                    default: break;
                }
            }
            bool identity = plain && st.fx[i] == 1 && st.fy[i] == 1;
            dk::SpecializeTexture(pk, i, (sh.unit_w >> i) & 1, identity, unorm);
        }
    }
    bool atest = Simple(s, kMAlphaTestEnable) != 0;
    sh.pkey = Hash(&pk, sizeof(pk)) ^ (atest ? 0 : 0xA1FA7E57ull);
    if (last_ps_ && last_ps_key_ == sh.pkey) {
        sh.ps = last_ps_;
    } else {
        auto pit = pshaders_.find(sh.pkey);
        auto pp = ppending_.find(sh.pkey);
        if (pit != pshaders_.end()) {
            sh.ps = pit->second;
        } else if (pp != ppending_.end()) {
            auto t = StatsStart();
            ShaderCache::Result r = shaders_.Resume(pp->second, Defer(s, sh));
            if (stats_) perf_.compile += Ms(t);
            if (r.blocked) {
                if (passes_) async_.sync_ms += Ms(t);
                sh.blocked = true;
            }
            if (r.pending) {
                sh.ps_pending = true;
            } else {
                ppending_.erase(pp);
                sh.ps = r.shader;
                pshaders_[sh.pkey] = sh.ps;
                if (stats_) perf_.compiles++;
            }
        } else {
            auto t = StatsStart();
            std::string glsl = dk::PixelGlsl(pk, atest);
            // diagnostics: CT_DIAG_TC_PS=<key> (hex, as the trace prints it) colours that shader's pixels by its stage 0
            // coordinates in its texture (red x, green y, wrapped), to tell collapsed coordinates from a wrong source
            static const uint64_t tc_ps = [] {
                const char* e = std::getenv("CT_DIAG_TC_PS");
                return e ? uint64_t(std::strtoull(e, nullptr, 16)) : 0ull;
            }();
            if (tc_ps && sh.pkey == tc_ps) {
                size_t at = glsl.rfind("o_color = outc;");
                if (at != std::string::npos)
                    glsl.insert(at + 15, "\no_color = vec4(fract((tc0.xy / tc0.w) / texsize[0].xy), isnan(tc0.x) ? 1.0 : 0.0, 1.0);\n");
            }
            ShaderCache::Result r = shaders_.Request(ShaderCache::kFragment, glsl, Defer(s, sh));
            if (stats_) perf_.compile += Ms(t);
            if (r.blocked && shaders_.Async()) {
                if (passes_) async_.sync_ms += Ms(t);
                sh.blocked = true;
            }
            if (r.pending) {
                ppending_[sh.pkey] = r.hash;
                sh.ps_pending = true;
            } else {
                sh.ps = r.shader;
                pshaders_[sh.pkey] = sh.ps;
                if (stats_) perf_.compiles++;
            }
        }
        if (!sh.ps_pending) {
            last_ps_key_ = sh.pkey;
            last_ps_ = sh.ps;
        }
    }
    if (diag_ && Traced()) {
        static std::unordered_set<uint64_t> listed;
        if (listed.insert(sh.pkey).second) {
            std::string g = dk::PixelGlsl(pk, atest);
            for (size_t p = 0, q; p < g.size(); p = q + 1) {
                q = g.find('\n', p);
                if (q == std::string::npos) q = g.size();
                LOGI("deko3d: trace pglsl %016llX | %s", (unsigned long long)sh.pkey, g.substr(p, q - p).c_str());
            }
        }
        LOGI("deko3d: trace pixel %016llX", (unsigned long long)sh.pkey);
    }
    // diagnostics: CT_DIAG_SKIP_PS=<key>[,<key>...] (hex pixel keys as the trace prints them) drops those draws
    static const std::vector<uint64_t> skip_ps = [] {
        std::vector<uint64_t> v;
        if (const char* e = std::getenv("CT_DIAG_SKIP_PS"))
            for (const char* p = e; *p;) {
                char* end;
                uint64_t key = std::strtoull(p, &end, 16);
                if (end == p) break;
                v.push_back(key);
                p = *end ? end + 1 : end;
            }
        return v;
    }();
    if (!skip_ps.empty() && std::find(skip_ps.begin(), skip_ps.end(), sh.pkey) != skip_ps.end()) {
        fate = "skipped";
        return;
    }
    if (passes_ && sh.blocked && sh.keep) {
        async_.kept++;
        for (int i = 0; i < 6; i++)
            if (sh.keep == kKeepReasons[i]) async_.kept_by[i]++;
    }
    if (shaders_.Async()) {
        // a base pass (depth tested and written, not EQUAL) and the later passes over it (EQUAL): with the base
        // skipped while its shader compiles, its later passes are too, so a light pass never lands on what another
        // object left in the depth and the destination alpha
        const bool tested = draw_ds_ && s.rs[kRsZEnable];
        const bool equal = tested && Simple(s, kMZFunc) == 0x202;  // GL_EQUAL
        const bool base = tested && !equal && Simple(s, kMZWriteEnable);
        if (sh.ps_pending) {
            SkipCompiling(s);
            fate = "shader compiling";
            return;
        }
        if (base) base_skipped_ = nullptr;
        if (equal && base_skipped_ == draw_rt_ && base_frame_ == frame_ && !Keep(s, sh)) {
            if (passes_) async_.dependent++;
            fate = "base pass compiling";
            return;
        }
    }
    if (!sh.vs || !sh.ps) {
        if (diag_) census_.drop_shader++;
        fate = !sh.vs ? "no vertex shader" : "no pixel shader";
        return;
    }
    if (diag_) CountDraw(s, a, pk, st);
    // every ten seconds, the draws of one frame outside the scene pass, described
    if (diag_ && auto_diag_ && frame_ % trace_every_ == 1 && bound_rt_ && (!bound_ds_ || bound_rt_->gw != guest_w_)) {
        char tx[384];
        size_t o = 0;
        for (int i = 0; i < 4 && o < sizeof(tx) - 96; i++) {
            if (!st.has[i]) continue;
            const TextureDesc& d = st.desc[i];
            const auto& t = s.tss[size_t(i)];
            o += std::snprintf(tx + o, sizeof(tx) - o, " t%d %08X %ux%u f%02X%s%s k%.2f mode %u filt %u/%u/%u addr %u/%u", i, d.data, d.width,
                               d.height, d.format, st.rt[i] ? " rt" : "", st.img[i] && bound_rt_->fb && st.img[i] == bound_rt_->fb.get() ? " fb" : "",
                               st.kx[i], pk.programmable ? (pk.tex_modes >> (i * 5)) & 0x1F : pk.ff[i][0], t[kTssMinFilter], t[kTssMagFilter],
                               t[kTssMipFilter], t[kTssAddressU], t[kTssAddressV]);
        }
        LOGI("deko3d: draw into %ux%u%s%s prim %u count %u verts %u idx %u quad %d blend %u %X/%X ztest %u prog %u combiners %X final %X/%X%s",
             bound_rt_->gw, bound_rt_->gh, bound_rt_->img.w != bound_rt_->gw ? "*" : "", bound_ds_ ? "+z" : "", prim, count, a.vertex_count,
             a.index_count, int(sh.quad), Simple(s, kMBlendEnable), Simple(s, kMSrcBlend), Simple(s, kMDestBlend), s.rs[kRsZEnable],
             pk.programmable, pk.count, pk.final_abcd, pk.final_efg, tx);
    }
    if (passes_ && frame_ % kShaderFrame == kShaderFrame / 2 && bound_rt_ && Cur().marks.size() + 64 < kMarks) {
        // the frame timed by pixel shader: a mark where the shader changes within a pass
        uint64_t label = kShaderMark | (sh.pkey & ~kShaderMark);
        if (label != shader_marked_) {
            Mark(label);
            shader_marked_ = label;
            if (!shader_what_.count(label)) {
                char what[160];
                std::snprintf(what, sizeof(what), "%ux%u%s %s c%X modes %X%s%s blend %X/%X", bound_rt_->gw, bound_rt_->gh,
                              bound_ds_ ? "+z" : "", pk.programmable ? "ps" : "ff", pk.count, pk.programmable ? pk.tex_modes : pk.ff[0][0],
                              sh.quad ? (sh.gs ? " quad-gs" : " quad") : "", pk.alphakill ? " kill" : "",
                              Simple(s, kMBlendEnable) ? Simple(s, kMSrcBlend) : 0, Simple(s, kMBlendEnable) ? Simple(s, kMDestBlend) : 0);
                shader_what_[label] = what;
            }
        }
    }
    if ((diag_ || passes_) && !Cur().mark_draws.empty()) Cur().mark_draws.back() += Simple(s, kMBlendEnable) ? 0x10001 : 1;
    std::array<const DkShader*, 3> shaders{sh.vs, sh.ps, sh.gs ? quad_gs_ : nullptr};
    if (Changed(shader_cache_, shaders))
        dkCmdBufBindShaders(cmd_, DkStageFlag_GraphicsMask, shaders.data(), sh.gs ? 3 : 2);

    uint32_t gw, gh;
    SurfaceSize(bound_rt_ ? s.rt : s.zs, gw, gh);
    SetPipelineState(s, a);
    auto tc = StatsStart();
    SetConstants(s, sh, st, gw, gh, points);
    if (stats_) perf_.consts += Ms(tc);
    SetSamplersAndTextures(s, a, st);
    SetViewportScissor(s, gw);
    bool counting = s.simple[kMCountEnable >> 2] != 0;
    uint32_t before = 0;
    if (counting) {
        before = report_next_++ % kReportSlots;
        dkCmdBufReportCounter(cmd_, DkCounter_SamplesPassed, reports_mem_.gpu + before * 16);
    }
    // the targets' render stamped again: a barrier the samplers took since BindTargets started a new epoch, and a
    // draw sampling these targets next has to see this draw's writes in it (else every other glow chain step read
    // its input unsynchronised on the console, the haze over the scene)
    // the debug menu: the re-stamp off for an A/B (stamp fix), or a full barrier before every draw
    if (draw_sync_) {
        if (draw_barrier_) Barrier();
        if (stamp_fix_) {
            if (bound_rt_) HazardsDone(bound_rt_->img, Access::Render);
            if (bound_ds_) HazardsDone(bound_ds_->img, Access::Render);
        }
    }
    auto tg = StatsStart();
    DrawGeometry(a);
    if (stats_) perf_.geometry += Ms(tg);
    if (counting) {
        uint32_t after = report_next_++ % kReportSlots;
        dkCmdBufReportCounter(cmd_, DkCounter_SamplesPassed, reports_mem_.gpu + after * 16);
        Target* ct = bound_rt_ ? bound_rt_ : bound_ds_;
        counted_.push_back({before, after, float(AW(*ct)) * AH(*ct) / (float(ct->gw) * ct->gh)});
    }
    if (stats_) perf_.draw += Ms(t0);
}

// reports whose frame the GPU has finished, written as the console's GPU writes them: time, count, then 0 for done
void DekoBackend::DeliverReports() {
    uint64_t done = done_through_.load();
    size_t kept = 0;
    for (size_t i = 0; i < reports_.size(); i++) {
        Report& r = reports_[i];
        if (r.frame >= done) {
            reports_[kept++] = std::move(r);
            continue;
        }
        uint64_t pixels = 0;
        for (const Counted& c : r.counted) {
            uint64_t a, b;
            std::memcpy(&a, reports_mem_.cpu + c.before * 16, 8);
            std::memcpy(&b, reports_mem_.cpu + c.after * 16, 8);
            pixels += uint64_t(double(b - a) / c.area + 0.5);
        }
        kernel::W32(r.va + 0, uint32_t(frame_));
        kernel::W32(r.va + 4, 0);
        // host samples to guest pixels
        kernel::W32(r.va + 8, uint32_t(pixels));
        std::atomic_thread_fence(std::memory_order_release);
        kernel::W32(r.va + 12, 0);
    }
    reports_.resize(kept);
}

// --- clear, copy ---

void DekoBackend::Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
                        uint32_t stencil) {
    if (flags & kClearOcclusion) return;  // ambient occlusion: the console picture has none
    Target* rt = (flags & kClearTarget) ? EnsureTarget(s.rt, false) : nullptr;
    Target* ds = (flags & (kClearZ | kClearStencil)) ? EnsureTarget(s.zs, true) : nullptr;
    if (rt && ds && (rt->gw != ds->gw || rt->gh != ds->gh)) ds = nullptr;
    if (!rt && !ds) return;
    ++draw_epoch_;  // clears overwrite the scissor
    // pixels the CPU wrote before this clear go in first, a later upload would paint over the clear
    if (rt && LatchCpuWrite(*rt)) UploadTarget(*rt, s.rt);
    BindRenderTargets(rt, ds);
    Target* t = rt ? rt : ds;
    std::vector<DkScissor> rs;
    int W = int(AW(*t)), H = int(AH(*t));
    float scx = float(W) / float(t->gw), scy = float(H) / float(t->gh);
    auto add = [&](int x0, int y0, int x1, int y1) {
        x0 = std::clamp(int(x0 * scx), 0, W), x1 = std::clamp(int(x1 * scx), 0, W);
        y0 = std::clamp(int(y0 * scy), 0, H), y1 = std::clamp(int(y1 * scy), 0, H);
        if (x1 > x0 && y1 > y0) rs.push_back({uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0)});
    };
    if (count && rects) {
        for (uint32_t i = 0; i < count; i++) {
            int32_t r[4];
            std::memcpy(r, rects + size_t(i) * sizeof(r), sizeof(r));
            add(r[0], r[1], r[2], r[3]);
        }
    } else {
        const auto& v = s.viewport;
        add(int(v.x), int(v.y), int(v.x + v.w), int(v.y + v.h));
    }
    float col[4];
    Color(color, col);
    // diagnostics: CT_DIAG_MAGENTA=1 clears in magenta too, to tell the draws from the way to the display
    static const bool magenta = [] {
        const char* e = std::getenv("CT_DIAG_MAGENTA");
        return e && *e == '1';
    }();
    if (magenta) col[0] = 1, col[1] = 0, col[2] = 1, col[3] = 1;
    if (diag_) LOG_FIRST(20, "deko3d: clear %X color %08X %u rects into %ux%u at frame %llu", flags, color, uint32_t(rs.size()),
                         t->gw, t->gh, (unsigned long long)frame_);
    if (diag_ && Traced())
        LOGI("deko3d: trace clear %X color %08X into %08X", flags, color, t->data);
    // D3DCLEAR_TARGET_R/G/B/A (0x10 to 0x80): only the channels asked for, as the console clears
    const uint32_t mask = (flags & 0x10 ? DkColorMask_R : 0) | (flags & 0x20 ? DkColorMask_G : 0) |
                          (flags & 0x40 ? DkColorMask_B : 0) | (flags & 0x80 ? DkColorMask_A : 0);
    // a whole clear (the async shaders' Fresh): one rect over the target's drawn part, its RGB or its depth
    if (rs.size() == 1 && rs[0].x == 0 && rs[0].y == 0 && rs[0].width == uint32_t(W) && rs[0].height == uint32_t(H)) {
        constexpr uint32_t kRgb = DkColorMask_R | DkColorMask_G | DkColorMask_B;
        if (rt && (mask & kRgb) == kRgb) ClearedWhole(*rt);
        if (ds && (flags & kClearZ)) ClearedWhole(*ds);
    }
    for (const DkScissor& sc : rs) {
        dkCmdBufSetScissors(cmd_, 0, &sc, 1);
        if (rt) dkCmdBufClearColor(cmd_, 0, mask, col);
        if (ds) dkCmdBufClearDepthStencil(cmd_, (flags & kClearZ) != 0, std::clamp(z, 0.0f, 1.0f),
                                          (flags & kClearStencil) ? 0xFF : 0, uint8_t(stencil));
    }
    if (rt) rt->drawn = true;
    if (ds) DepthDrawn(*ds);
    list_work_ = true;
}

void DekoBackend::Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points, float, float) {
    Target* src_t = FindTarget(src, false);
    if (diag_ && Traced())
        LOGI("deko3d: trace copy %08X -> %08X, %u rects, source %s", mem::VirtualFromPhysical(src.data),
             mem::VirtualFromPhysical(dst.data), count, !src_t ? "in memory" : src_t->drawn ? "drawn" : "not drawn");
    // pixels the CPU made: the copy happens in memory, textures and targets pick it up from there
    if (!src_t || !src_t->drawn) {
        if (!CopySurfaceMemory(src, dst, count, src_rects, dst_points)) {
            LOG_FIRST(8, "deko3d: CopyRects %08X to %08X skipped", src.data, dst.data);
        } else if (Target* dst_t = FindTarget(dst, false)) {
            UploadTarget(*dst_t, dst);
        }
        return;
    }
    Target* dst_t = EnsureTarget(dst, false);
    if (!dst_t || src_t == dst_t) return;
    Hazard(src_t->img, Access::CopyRead);
    Hazard(dst_t->img, Access::CopyWrite);
    if (bound_rt_ == dst_t) bound_rt_ = bound_ds_ = nullptr;
    Drawn(*dst_t);
    DkImageView sv, dv;
    ImageView(src_t->img, sv);
    ImageView(dst_t->img, dv);
    bool listed = count && src_rects;
    uint32_t n = listed ? count : 1;
    for (uint32_t i = 0; i < n; i++) {
        int32_t l = 0, t = 0, r = int32_t(std::min(src_t->gw, dst_t->gw)), b = int32_t(std::min(src_t->gh, dst_t->gh));
        int32_t dx = 0, dy = 0;
        if (listed) {
            uint32_t p = src_rects + i * 16;
            l = int32_t(kernel::R32(p)), t = int32_t(kernel::R32(p + 4)), r = int32_t(kernel::R32(p + 8)), b = int32_t(kernel::R32(p + 12));
            dx = l, dy = t;
            if (dst_points) dx = int32_t(kernel::R32(dst_points + i * 8)), dy = int32_t(kernel::R32(dst_points + i * 8 + 4));
        }
        l = std::max(l, 0), t = std::max(t, 0);
        r = std::min(r, int32_t(src_t->gw)), b = std::min(b, int32_t(src_t->gh));
        if (r <= l || b <= t || dx < 0 || dy < 0 || dx >= int32_t(dst_t->gw) || dy >= int32_t(dst_t->gh)) continue;
        uint32_t w = std::min<uint32_t>(r - l, dst_t->gw - dx), h = std::min<uint32_t>(b - t, dst_t->gh - dy);
        // guest pixels to each target's host pixels
        auto hx = [this](const Target& g, uint32_t v) { return uint32_t(uint64_t(v) * AW(g) / g.gw); };
        auto hy = [this](const Target& g, uint32_t v) { return uint32_t(uint64_t(v) * AH(g) / g.gh); };
        uint32_t sl = hx(*src_t, l), st = hy(*src_t, t), dl = hx(*dst_t, dx), dt = hy(*dst_t, dy);
        DkImageRect sr{sl, st, 0, hx(*src_t, l + w) - sl, hy(*src_t, t + h) - st, 1};
        DkImageRect dr{dl, dt, 0, hx(*dst_t, dx + w) - dl, hy(*dst_t, dy + h) - dt, 1};
        if (!sr.width || !sr.height || !dr.width || !dr.height) continue;
        // the 2D engine either way, the copy engine is slow on block linear images
        bool same = sr.width == dr.width && sr.height == dr.height;
        dkCmdBufBlitImage(cmd_, &sv, &sr, &dv, &dr, same ? DkBlitFlag_FilterNearest : DkBlitFlag_FilterLinear, 0);
    }
    dst_t->drawn = true;
    list_work_ = true;
}

// --- read backs ---

// the CPU reads a surface the GPU drew: bring the pixels back
void DekoBackend::Sync(uint32_t data, uint32_t) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || !it->second.drawn || TargetStale(data)) return;
    auto t0 = StatsStart();
    if (stats_) perf_.syncs++;
    LOG_FIRST(8, "deko3d: read back of %08X (%ux%u)", data, it->second.gw, it->second.gh);
    Target& t = it->second;
    std::vector<uint8_t> px;
    if (!ReadTarget(t, px)) return;
    // colour targets are 32 bit in guest memory, rows padded to 64 bytes or swizzled
    uint8_t* guest = static_cast<uint8_t*>(kernel::HostPtr(data));
    ToGuest(guest, px.data(), t.gw, t.gh, t.swizzled);
    if (t.swizzled) px.assign(guest, guest + size_t(t.gw) * t.gh * 4);  // as Changed compares it
    t.read = std::move(px);
    t.drawn = false;
    t.sig = MemSig(t.data, t.bytes);
    if (stats_) perf_.sync += Ms(t0);
}

// A NOOVERWRITE lock: the newest copy the GPU has finished (a frame or two old) goes to guest memory and a new copy is
// recorded for a later lock, so the CPU never waits; the first lock of a surface waits in Sync
void DekoBackend::SyncLate(uint32_t data) {
    if (!DeliverLate(data)) Sync(data, 0);
    RecordLate(data);
}

// the newest finished copy into guest memory; any thread (the title's, with the render thread)
bool DekoBackend::DeliverLate(uint32_t data) {
    std::lock_guard lock(late_m_);
    auto it = late_.find(data);
    if (it == late_.end()) return false;
    Late& l = it->second;
    uint64_t done = done_through_.load();
    int best = -1;
    for (int i = 0; i < int(kFrames + 1); i++)
        if (l.buf[i] && l.frame[i] && l.frame[i] - 1 < done && (best < 0 || l.frame[i] > l.frame[best])) best = i;
    if (best < 0) return false;
    if (l.frame[best] != l.delivered) {
        armDCacheFlush(l.buf[best].cpu, l.gw * l.gh * 4);
        ToGuest(static_cast<uint8_t*>(kernel::HostPtr(data)), l.buf[best].cpu, l.gw, l.gh, l.swizzled);
        l.delivered = l.frame[best];
    }
    // the signature of what guest memory holds now, taken here on the title's thread before it writes more; RecordLate
    // gives it to the target (computed there, on the render thread, it raced the title's writes)
    l.delivered_sig = MemSig(data, GuestPitch(l.gw) * l.gh);
    l.sig_ready = true;
    return true;
}

// a copy for a later lock, in order with the draws, into a slot no frame in flight writes
void DekoBackend::RecordLate(uint32_t data) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || TargetStale(data)) return;
    Target& t = it->second;
    LOG_FIRST(8, "deko3d: late read back of %08X (%ux%u)", data, t.gw, t.gh);
    t.read.clear();
    std::lock_guard lock(late_m_);
    Late& l = late_[data];
    // what DeliverLate wrote is no CPU write to upload back (a Sync instead set t.sig itself)
    if (l.sig_ready && l.gw == t.gw && l.gh == t.gh) t.sig = l.delivered_sig;
    l.sig_ready = false;
    if (l.gw != t.gw || l.gh != t.gh) {
        for (Mem& m : l.buf)
            if (m) Cur().read_garbage.push_back(m), m = Mem{};
        l = Late{};
        l.gw = t.gw;
        l.gh = t.gh;
    }
    l.swizzled = t.swizzled;
    uint64_t done = done_through_.load();
    uint32_t slot = l.next;
    if (l.frame[slot] && l.frame[slot] - 1 >= done) return;
    if (!l.buf[slot] && !read_heap_.Alloc(t.gw * t.gh * 4, 256, l.buf[slot])) return;
    if (!ReadTargetInto(t, l.buf[slot])) return;
    l.frame[slot] = frame_ + 1;  // done once present frame_ is
    l.next = (slot + 1) % (kFrames + 1);
}

// --- present ---

void DekoBackend::WaitFrame(uint64_t n) {
    DkFence fence;
    {
        std::lock_guard lock(present_m_);
        uint32_t i = uint32_t(n % std::size(present_n_));
        // not presented yet, or so long ago that its slot holds a later present: nothing to wait for
        if (present_n_[i] != n + 1) return;
        fence = present_fence_[i];
    }
    auto t = StatsStart();
    dkFenceWait(&fence, -1);
    if (stats_) wait_ns_ += uint64_t(Ms(t) * 1e6);
}

bool DekoBackend::FrameDone(uint64_t n) {
    if (n < done_through_.load()) return true;
    DkFence fence;
    {
        std::lock_guard lock(present_m_);
        uint32_t i = uint32_t(n % std::size(present_n_));
        if (present_n_[i] > n + 1) return true;   // four presents later: the title waited for it long ago
        if (present_n_[i] != n + 1) return false;  // not presented yet
        fence = present_fence_[i];
    }
    return dkFenceWait(&fence, 0) == DkResult_Success;
}

// the front buffer as a TGA, top down
void DekoBackend::Screenshot(const Surface& front) {
    Target* t = FindTarget(front, false);
    if (!t) return;
    WriteTargetTga(*t, "");
    // diagnostics (or the debug menu's dump): every colour target too, shot_N_<data>.tga, the front buffer's own data named
    if (diag_ || dump_now_) {
        std::vector<Target*> all;
        for (auto& [key, other] : targets_)
            if (!other.depth && other.gw >= 16) all.push_back(&other);  // the glow chain down to 16x16
        LOGI("deko3d: shot front %08X", t->data);
        for (Target* o : all) {
            char suffix[16];
            std::snprintf(suffix, sizeof(suffix), "_%08X", o->data);
            WriteTargetTga(*o, suffix);
        }
    }
}

void DekoBackend::WriteTargetTga(Target& tg, const char* suffix) {
    Target* t = &tg;
    std::vector<uint8_t> px;
    if (!ReadTarget(*t, px)) return;
    char name[96];
    std::snprintf(name, sizeof(name), "sdmc:/switch/chaostheory/shot_%05llu%s.tga", (unsigned long long)frame_, suffix);
    FILE* f = std::fopen(name, "wb");
    if (!f) return;
    uint8_t hd[18] = {0, 0, 2};
    hd[12] = uint8_t(t->gw), hd[13] = uint8_t(t->gw >> 8), hd[14] = uint8_t(t->gh), hd[15] = uint8_t(t->gh >> 8);
    hd[16] = 32;
    hd[17] = 0x28;  // 8 alpha bits, top left origin
    // CT_RENDER_DIAG: the alpha channel (the lights' destination alpha masks) beside it as grey, shot_N<suffix>_a.tga
    if (diag_ || dump_now_) {
        char aname[100];
        std::snprintf(aname, sizeof(aname), "sdmc:/switch/chaostheory/shot_%05llu%s_a.tga", (unsigned long long)frame_, suffix);
        if (FILE* a = std::fopen(aname, "wb")) {
            uint8_t ah[18] = {0, 0, 3};
            std::memcpy(ah + 12, hd + 12, 4);
            ah[16] = 8, ah[17] = 0x20;
            std::vector<uint8_t> alpha(px.size() / 4);
            for (size_t i = 0; i < alpha.size(); i++) alpha[i] = px[i * 4 + 3];
            std::fwrite(ah, 1, sizeof(ah), a);
            std::fwrite(alpha.data(), 1, alpha.size(), a);
            std::fclose(a);
        }
    }
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    std::fwrite(hd, 1, sizeof(hd), f);
    std::fwrite(px.data(), 1, px.size(), f);
    std::fclose(f);
    LOGI("deko3d: screenshot %s", name);
}

void DekoBackend::Present(const Surface& front) {
    auto t0 = StatsStart();
    Target* t = EnsureTarget(front, false);
    if (t && LatchCpuWrite(*t)) UploadTarget(*t, front);

    // shots of the title's front buffer (shot_N.tga) and of the display picture (shot_N_display.tga):
    // sdmc:/switch/chaostheory/snap asks for one of each (removed after), sdmc:/switch/chaostheory/shots holding N for a front
    // buffer shot every N frames and a display shot every 4N
    // and each frame of a CT_TRACE_SECONDS window, the targets with them
    bool shot = (auto_diag_ && shot_every_ && frame_ % shot_every_ == 0 && frame_) || (diag_ && trace_now_) || dump_now_;
    bool shot_out = (shot && auto_diag_ && shot_every_ && frame_ % (shot_every_ * 4) == 0) || dump_now_;
    if (Clock::now() >= shot_check_) {
        shot_check_ = Clock::now() + std::chrono::seconds(1);
        if (FILE* f = std::fopen("sdmc:/switch/chaostheory/snap", "r")) {
            std::fclose(f);
            std::remove("sdmc:/switch/chaostheory/snap");
            shot = shot_out = true;
        }
    }
    if (shot && t) Screenshot(front);

    // the docked display is 1080p, handheld 720p
    bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    uint32_t want_w = docked ? 1920 : 1280, want_h = docked ? 1080 : 720;
    if (want_w != disp_w_) {
        Submit(true);
        dkQueueWaitIdle(queue_);
        DestroySwapchain();
        CreateSwapchain(want_w, want_h);
        LOGI("deko3d: display %ux%u", want_w, want_h);
    }

    if (ramp_dirty_) {
        ramp_dirty_ = false;
        ramp_identity_ = true;
        for (size_t i = 0; i < sizeof(ramp_); ++i) {
            if (ramp_[i] != uint8_t(i)) {
                ramp_identity_ = false;
                break;
            }
        }
        uint8_t px[256 * 4];
        for (int i = 0; i < 256; i++)
            px[i * 4] = ramp_[512 + i], px[i * 4 + 1] = ramp_[256 + i], px[i * 4 + 2] = ramp_[i], px[i * 4 + 3] = 255;
        UploadPixels(lut_, 0, 0, px, sizeof(px), 256, 1, 1, sizeof(px), 1);
    }

    // the frame's scene to the GPU before the display image: the queue's wait for the image (it is released when the
    // display is done with it) then holds back only the present pass, not the whole frame. The mark before keeps that
    // wait out of the last pass's time
    Mark(5);
    Submit(false);
    int slot_img = -1;
    DkFence acquire{};
    dkSwapchainAcquireImage(swap_, &slot_img, &acquire);
    dkQueueWaitFence(queue_, &acquire);
    Img& out = swap_img_[slot_img];
    // black bars, then the picture at 4:3 (16:9 when the console reports a widescreen display), as large as fits
    DkImageView ov;
    dkImageViewDefaults(&ov, &out.image);
    const DkImageView* colors[1] = {&ov};
    dkCmdBufBindRenderTargets(cmd_, colors, 1, nullptr);
    Mark(1);  // the present pass
    bound_rt_ = bound_ds_ = nullptr;
    DkScissor full{0, 0, disp_w_, disp_h_};
    dkCmdBufSetScissors(cmd_, 0, &full, 1);
    float aspect = app::Widescreen() ? 16.0f / 9.0f : 4.0f / 3.0f;
    float vw = std::min(float(disp_w_), disp_h_ * aspect), vh = vw / aspect;
    // bars only when the picture leaves some: a full display is all written by the blit
    if (!t || uint32_t(vw) < disp_w_ || uint32_t(vh) < disp_h_) dkCmdBufClearColorFloat(cmd_, 0, DkColorMask_RGBA, 0, 0, 0, 1);
    if (t) {
        uint32_t x = uint32_t((disp_w_ - vw) / 2), y = uint32_t((disp_h_ - vh) / 2);
        // a 3D pass (the ramp's lookup on the way): after the scene with a fragment barrier at most, where the 2D
        // engine's blit took a full one
        if (present_vs_ && present_ps_) {
            PresentPass(*t, x, y, uint32_t(vw), uint32_t(vh));
        } else {
            // the 2D engine reads the picture after the 3D engine finished it and cleared the bars
            Barrier();
            HazardsDone(t->img, Access::CopyRead);
            DkImageView sv;
            ImageView(t->img, sv);
            DkImageRect sr{0, 0, 0, AW(*t), AH(*t), 1}, dr{x, y, 0, uint32_t(vw), uint32_t(vh), 1};
            dkCmdBufBlitImage(cmd_, &sv, &sr, &ov, &dr, DkBlitFlag_FilterLinear, 0);
        }
    }
    if (dbgmenu::Open()) DrawMenu();
    Slot& slot = Cur();
    Mem out_mem;
    if (shot_out && read_heap_.Alloc(disp_w_ * disp_h_ * 4, 256, out_mem)) {
        // the finished picture, bars included, as the display gets it
        Barrier();
        DkImageRect r{0, 0, 0, disp_w_, disp_h_, 1};
        DkCopyBuf cb{out_mem.gpu, 0, 0};
        dkCmdBufCopyImageToBuffer(cmd_, &ov, &r, &cb, 0);
    }
    if (slot.spans % 2 == 1) SpanTimestamp();
    DkCmdList list = dkCmdBufFinishList(cmd_);
    dkQueueSubmitCommands(queue_, list);
    dkQueueSignalFence(queue_, &slot.fence, true);
    slot.pending = true;
    {
        std::lock_guard lock(present_m_);
        present_fence_[frame_ % 4] = slot.fence;
        present_n_[frame_ % 4] = frame_ + 1;
    }
    dkQueuePresentImage(queue_, swap_, slot_img);
    if (out_mem) {
        dkFenceWait(&slot.fence, -1);
        armDCacheFlush(out_mem.cpu, disp_w_ * disp_h_ * 4);
        char name[96];
        std::snprintf(name, sizeof(name), "sdmc:/switch/chaostheory/shot_%05llu_display.tga", (unsigned long long)frame_);
        if (FILE* f = std::fopen(name, "wb")) {
            uint8_t hd[18] = {0, 0, 2};
            hd[12] = uint8_t(disp_w_), hd[13] = uint8_t(disp_w_ >> 8), hd[14] = uint8_t(disp_h_), hd[15] = uint8_t(disp_h_ >> 8);
            hd[16] = 32;
            hd[17] = 0x28;
            std::fwrite(hd, 1, sizeof(hd), f);
            // RGBA rows to TGA's BGRA
            std::vector<uint8_t> row(disp_w_ * 4);
            for (uint32_t y = 0; y < disp_h_; y++) {
                const uint8_t* p = out_mem.cpu + size_t(y) * disp_w_ * 4;
                for (uint32_t x = 0; x < disp_w_; x++)
                    row[x * 4] = p[x * 4 + 2], row[x * 4 + 1] = p[x * 4 + 1], row[x * 4 + 2] = p[x * 4], row[x * 4 + 3] = 255;
                std::fwrite(row.data(), 1, row.size(), f);
            }
            std::fclose(f);
        }
        read_heap_.Free(out_mem);
    }
    frame_++;
    if (trace_t_hi_ > 0) {
        double t = std::chrono::duration<double>(Clock::now() - started_).count();
        trace_now_ = t >= trace_t_lo_ && t < trace_t_hi_;
    }
    g_presented.store(frame_, std::memory_order_relaxed);
    harness::g_frames = frame_;  // the pad script times its presses in presented frames
    // Keep the live readout independent of periodic reports. Prime the clock
    // when the menu opens so the first sample excludes time spent closed.
    const bool menu_open = dbgmenu::Open();
    if (stats_ || menu_open) {
        auto now = Clock::now();
        if (stats_ || menu_frame_)
            last_frame_ms_ = std::chrono::duration<double, std::milli>(now - last_present_t_).count();
        last_present_t_ = now;
    }
    menu_frame_ = menu_open;
    draws_frame_ = menu_draws_;
    menu_draws_ = 0;
    if (stats_) {
        intervals_.push_back(float(last_frame_ms_));
        perf_.present += Ms(t0);
        LogPerf();
        if (shaders_.Async()) LogAsyncShaders();
    }
    dump_now_ = false;
    BeginFrame();
    ApplyMenu();
    ReleaseOldTextures();
}

void DekoBackend::ShutdownForExit() {
    if (queue_) {
        dkQueueWaitIdle(queue_);
        if (swap_) dkSwapchainDestroy(swap_);
        swap_ = nullptr;
        dkQueueDestroy(queue_);
        queue_ = nullptr;
    }
    // every memory block, each of them heap pages nvdrv maps: the device's destruction leaves them
    std::vector<DkMemBlock> blocks;
    {
        std::lock_guard<std::mutex> lock(g_blocks_lock);
        blocks.swap(g_blocks);
    }
    for (auto b = blocks.rbegin(); b != blocks.rend(); ++b) dkMemBlockDestroy(*b);
    if (dev_) dkDeviceDestroy(dev_);
    dev_ = nullptr;
}

// the front buffer drawn over the display rect through the gamma lookup; the display image is bound
void DekoBackend::PresentPass(Target& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    ++draw_epoch_;
    Hazard(t.img, Access::Sample);
    Hazard(lut_, Access::Sample);
    // gl_FragCoord addresses the source directly only for an unscaled image at the origin.
    bool direct = ramp_identity_ && present_direct_ps_ && !x && !y && w == AW(t) && h == AH(t) &&
                  t.img.fmt == DkImageFormat_BGRA8_Unorm;
    const DkShader* shaders[2] = {present_vs_, direct ? present_direct_ps_ : present_ps_};
    dkCmdBufBindShaders(cmd_, DkStageFlag_GraphicsMask, shaders, 2);
    DkSampler lin;
    dkSamplerDefaults(&lin);
    lin.minFilter = lin.magFilter = DkFilter_Linear;
    lin.wrapMode[0] = lin.wrapMode[1] = lin.wrapMode[2] = DkWrapMode_ClampToEdge;
    DkSampler point;
    dkSamplerDefaults(&point);
    point.wrapMode[0] = point.wrapMode[1] = point.wrapMode[2] = DkWrapMode_ClampToEdge;
    DkResHandle handles[2] = {dkMakeTextureHandle(t.img.desc, SamplerSlot(lin)), dkMakeTextureHandle(lut_.desc, SamplerSlot(point))};
    if (descs_dirty_) {
        dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Descriptors);
        descs_dirty_ = false;
    }
    dkCmdBufBindTextures(cmd_, DkStage_Fragment, 0, handles, 2);
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkCmdBufBindColorState(cmd_, &cs);
    DkColorWriteState ws;
    dkColorWriteStateDefaults(&ws);
    dkCmdBufBindColorWriteState(cmd_, &ws);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = false;
    dkCmdBufBindDepthStencilState(cmd_, &ds);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(cmd_, &rs);
    float part[4] = {float(AW(t)) / float(t.img.w), float(AH(t)) / float(t.img.h), 0, 0};
    dkCmdBufPushConstants(cmd_, present_ubo_.gpu, present_ubo_.size, 0, sizeof(part), part);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, present_ubo_.gpu, present_ubo_.size);  // vertex slot 0 is the constants' again from BeginFrame
    dkCmdBufBindVtxAttribState(cmd_, nullptr, 0);
    dkCmdBufBindVtxBufferState(cmd_, nullptr, 0);
    DkViewport vp{float(x), float(y), float(w), float(h), 0, 1};
    dkCmdBufSetViewports(cmd_, 0, &vp, 1);
    DkScissor sc{x, y, w, h};
    dkCmdBufSetScissors(cmd_, 0, &sc, 1);
    dkCmdBufDraw(cmd_, DkPrimitive_Triangles, 3, 1, 0, 0);
}

// textures unused for ten seconds go once there are many: levels stream theirs in and out
void DekoBackend::ReleaseOldTextures() {
    constexpr uint64_t kSweepEvery = 60, kIdleFrames = 600;
    // zero copy ranges not drawn for ten seconds
    if (frame_ % kSweepEvery == 0)
        for (auto it = zc_.begin(); it != zc_.end();) it = it->second.seen + kIdleFrames < frame_ ? zc_.erase(it) : std::next(it);
    constexpr size_t kTexturesKept = 2048;
    if (frame_ % kSweepEvery != 0 || textures_.size() <= kTexturesKept) return;
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (it->second.frame + kIdleFrames < frame_) {
            FreeImage(it->second.img);
            it = textures_.erase(it);
        } else {
            ++it;
        }
    }
}

// every 15 frames toward the GPU time to hold: the time goes with the pixels, the square of dyn_; at most 0.05 a step,
// between the floor (dyn_min_, 0.75: 540p of 720p) and 1, inside 85% to 100% of the target left alone
void DekoBackend::DynamicResolution(double gpu_ms) {
    if (dyn_target_ <= 0) return;
    dyn_ms_ += gpu_ms;
    if (++dyn_frames_ < 15) return;
    double avg = dyn_ms_ / dyn_frames_;
    dyn_ms_ = 0;
    dyn_frames_ = 0;
    if (avg <= dyn_target_ && avg >= dyn_target_ * 0.85) return;
    float want = dyn_ * float(std::sqrt(dyn_target_ * 0.93 / avg));
    want = std::clamp(want, dyn_ - 0.05f, dyn_ + 0.05f);
    want = std::clamp(std::round(want * 64.0f) / 64.0f, dyn_min_, 1.0f);
    if (want != dyn_) LOG_FIRST(64, "deko3d: dynamic resolution %.3f (gpu %.2f ms)", want, avg);
    dyn_ = want;
}

// the graphics queue, with or without zcull (DkQueueFlags_DisableZcull is the queue's for its life)
bool DekoBackend::MakeQueue(bool zcull) {
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, dev_);
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_HighPrio | (zcull ? 0u : uint32_t(DkQueueFlags_DisableZcull));
    qm.commandMemorySize = 1u << 20;
    qm.flushThreshold = 128u << 10;
    queue_ = dkQueueCreate(&qm);
    return queue_ != nullptr;
}

// the debug menu's changes, at the start of a frame (the last one submitted, this one's commands not yet)
void DekoBackend::ApplyMenu() {
    if (trace_end_ && frame_ >= trace_end_) {
        diag_ = diag_saved_;
        trace_now_ = false;
        trace_end_ = 0;
        LOGI("debug menu: frame traced");
    }
    if (uint32_t acts = dbgmenu::TakeActions()) {
        if (acts & (1u << dbgmenu::kDumpNow)) dump_now_ = true;  // at this frame's present
        if ((acts & (1u << dbgmenu::kTraceNow)) && !trace_end_) {
            diag_saved_ = diag_;
            diag_ = true;
            trace_now_ = true;
            trace_end_ = frame_ + 1;
            LOGI("debug menu: tracing frame %llu", (unsigned long long)frame_);
        }
    }
    uint32_t gen = dbgmenu::Generation();
    if (gen == menu_gen_) return;
    menu_gen_ = gen;
    for (int i = 0; i < dbgmenu::kCount; i++) {
        int v = dbgmenu::Value(i);
        if (v == applied_[i]) continue;
        applied_[i] = v;
        switch (i) {
            case dbgmenu::kZcull:
                // a new queue: every frame in flight finished first, their fences the old queue's
                dkQueueWaitIdle(queue_);
                dkQueueDestroy(queue_);
                zcull_on_ = v != 0;
                if (!MakeQueue(zcull_on_)) {
                    LOGE("debug menu: no queue with zcull %d", int(zcull_on_));
                    zcull_on_ = !zcull_on_;
                    MakeQueue(zcull_on_);
                }
                for (Slot& sl : slots_) sl.pending = false;
                {
                    std::lock_guard lock(present_m_);
                    for (uint64_t& n : present_n_) n = 0;
                }
                done_through_.store(frame_);
                break;
            case dbgmenu::kRcpClamp:
                dk::g_rcp_clamp = v != 0;
                rcp_salt_ = v ? 0x5C1A3F0000000000ull : 0;
                break;
            case dbgmenu::kDynRes:
                if (v == 0) dyn_target_ = dyn_target_env_, dyn_ms_ = 0, dyn_frames_ = 0;
                else dyn_target_ = 0, dyn_ = v == 1 ? 1.0f : 0.75f;
                break;
            case dbgmenu::kLightBarriers: {
                // the feedback copies are made again: mode 2 draws them, so they need the render usage
                bool was = FbDrawn();
                light_barriers_ = v;
                if (was != FbDrawn())
                    for (auto& [key, t] : targets_)
                        if (t.fb) FreeImage(*t.fb), t.fb.reset();
                Barrier();
                break;
            }
            case dbgmenu::kFbDraw: {
                bool was = FbDrawn();
                fb_draw_ = v != 0;
                if (was != FbDrawn())
                    for (auto& [key, t] : targets_)
                        if (t.fb) FreeImage(*t.fb), t.fb.reset();
                Barrier();
                break;
            }
            case dbgmenu::kGlowTaps: glow_taps_ = uint32_t(v); break;
            case dbgmenu::kGlowFast: glow_fast_ = v; break;
            case dbgmenu::kAniso: aniso_ = uint32_t(v); break;
            case dbgmenu::kAlphaGuard: alpha_guard_ = v != 0; break;
            case dbgmenu::kSkipAlphaOnly: skip_alpha_only_ = v != 0; break;
            case dbgmenu::kSkipLit: skip_lit_ = v != 0; break;
            case dbgmenu::kSkipMultiply: skip_multiply_ = v != 0; break;
            case dbgmenu::kSkipGlow: skip_glow_ = v != 0; break;
            case dbgmenu::kAlphaZero: alpha_zero_ = v != 0; break;
            case dbgmenu::kAutoDiag: auto_diag_ = v != 0; break;
            case dbgmenu::kStampFix: stamp_fix_ = v != 0; break;
            case dbgmenu::kDrawBarrier: draw_barrier_ = v != 0; break;
            default: break;  // the next launch's (env.txt, written by the menu)
        }
    }
    menu_skip_ = skip_alpha_only_ || skip_lit_ || skip_multiply_ || skip_glow_;
    draw_sync_ = stamp_fix_ || draw_barrier_;
    ++draw_epoch_;  // pipeline state built from what changed
}

// the debug menu's draw skips (menu_skip_ on): alpha-only draws, lit passes (DST_ALPHA, ONE), multiply passes
// (DST_COLOR, ZERO), the glow chain: draws into its small square targets without depth (256 down to 16, each step of
// the chain) and the draws without a depth test that sample one of them (the composites onto the scene). Scene
// geometry sampling them (depth tested; the 128, 64 and 32 levels are read by many) stays: skipping it blacks out the scene
bool DekoBackend::MenuSkip(const State& s, const Stage& st) const {
    constexpr uint32_t kDestAlpha = 0x304, kDestColor = 0x306;  // D3DBLEND_DESTALPHA, D3DBLEND_DESTCOLOR
    if (skip_alpha_only_ && Simple(s, kMColorWriteEnable) == 0x01000000) return true;
    if ((skip_lit_ || skip_multiply_) && Simple(s, kMBlendEnable)) {
        uint32_t src = Simple(s, kMSrcBlend), dst = Simple(s, kMDestBlend);
        if (skip_lit_ && src == kDestAlpha && dst == 1) return true;
        if (skip_multiply_ && src == kDestColor && dst == 0) return true;
    }
    if (skip_glow_) {
        auto glow = [](uint32_t w, uint32_t h) { return w == h && w >= 16 && w <= 256 && !(w & (w - 1)); };
        if (bound_rt_ && !bound_ds_ && glow(bound_rt_->gw, bound_rt_->gh)) return true;
        if (!s.rs[kRsZEnable])
            for (int i = 0; i < 4; i++)
                if (st.has[i] && st.rt[i] && glow(st.desc[i].width, st.desc[i].height)) return true;
    }
    return false;
}

// the menu's panel over the display picture (bound), at whole pixel multiples: 2x at 720p, 3x at 1080p
void DekoBackend::DrawMenu() {
    if (!present_vs_) return;
    if (!menu_ps_) menu_ps_ = shaders_.Get(ShaderCache::kFragment, kMenuPs);
    if (!menu_img_.live() &&
        !CreateImage(menu_img_, DkImageType_2D, DkImageFormat_RGBA8_Unorm, dbgmenu::kWidth, dbgmenu::kHeight, 1, 1, DkImageFlags_Usage2DEngine))
        return;
    if (!menu_ps_) return;
    menu_px_.resize(size_t(dbgmenu::kWidth) * dbgmenu::kHeight * 4);
    dbgmenu::Readout r{last_frame_ms_, last_gpu_ms_, double(dyn_), draws_frame_};
    dbgmenu::Rasterize(menu_px_.data(), r);
    UploadPixels(menu_img_, 0, 0, menu_px_.data(), dbgmenu::kWidth * 4, dbgmenu::kWidth, dbgmenu::kHeight, 1, dbgmenu::kWidth * 4,
                 dbgmenu::kHeight);
    Barrier();  // the picture's blit or present pass, and the upload, before the blend over them
    ++draw_epoch_;
    Hazard(menu_img_, Access::Sample);
    const DkShader* shaders[2] = {present_vs_, menu_ps_};
    dkCmdBufBindShaders(cmd_, DkStageFlag_GraphicsMask, shaders, 2);
    DkSampler point;
    dkSamplerDefaults(&point);
    point.wrapMode[0] = point.wrapMode[1] = point.wrapMode[2] = DkWrapMode_ClampToEdge;
    DkResHandle h = dkMakeTextureHandle(menu_img_.desc, SamplerSlot(point));
    if (descs_dirty_) {
        dkCmdBufBarrier(cmd_, DkBarrier_None, DkInvalidateFlags_Descriptors);
        descs_dirty_ = false;
    }
    dkCmdBufBindTextures(cmd_, DkStage_Fragment, 0, &h, 1);
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkColorStateSetBlendEnable(&cs, 0, true);
    dkCmdBufBindColorState(cmd_, &cs);
    DkBlendState bs;
    dkBlendStateDefaults(&bs);
    dkBlendStateSetOps(&bs, DkBlendOp_Add, DkBlendOp_Add);
    dkBlendStateSetFactors(&bs, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_Zero, DkBlendFactor_One);
    dkCmdBufBindBlendState(cmd_, 0, &bs);
    DkColorWriteState ws;
    dkColorWriteStateDefaults(&ws);
    dkCmdBufBindColorWriteState(cmd_, &ws);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = false;
    dkCmdBufBindDepthStencilState(cmd_, &ds);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(cmd_, &rs);
    float part[4] = {1, 1, 0, 0};
    dkCmdBufPushConstants(cmd_, present_ubo_.gpu, present_ubo_.size, 0, sizeof(part), part);
    dkCmdBufBindUniformBuffer(cmd_, DkStage_Vertex, 0, present_ubo_.gpu, present_ubo_.size);
    dkCmdBufBindVtxAttribState(cmd_, nullptr, 0);
    dkCmdBufBindVtxBufferState(cmd_, nullptr, 0);
    uint32_t scale = std::max(1u, disp_h_ / 360);
    uint32_t w = std::min(disp_w_, dbgmenu::kWidth * scale), hh = std::min(disp_h_, dbgmenu::kHeight * scale);
    uint32_t x = std::min(disp_w_ - w, 8 * scale), y = std::min(disp_h_ - hh, 8 * scale);
    DkViewport vp{float(x), float(y), float(dbgmenu::kWidth * scale), float(dbgmenu::kHeight * scale), 0, 1};
    dkCmdBufSetViewports(cmd_, 0, &vp, 1);
    DkScissor sc{x, y, w, hh};
    dkCmdBufSetScissors(cmd_, 0, &sc, 1);
    dkCmdBufDraw(cmd_, DkPrimitive_Triangles, 3, 1, 0, 0);
}

void DekoBackend::Mark(uint64_t label) {
    if (!diag_ && !roi_ && !passes_) return;
    Slot& slot = Cur();
    if (slot.marks.size() >= kMarks) return;
    dkCmdBufReportCounter(cmd_, DkCounter_Timestamp, reports_mem_.gpu + MarkSlot(uint32_t(slot.marks.size())) * 16);
    slot.marks.push_back(label);
    slot.mark_draws.push_back(0);
    if (!(label & kShaderMark)) shader_marked_ = 0;
}


void DekoBackend::CountDraw(const State& s, const Assembled& a, const PixelKey& pk, const Stage& st) {
    Census& c = census_;
    bool prog = pk.programmable != 0;
    (prog ? c.prog : c.ff)++;
    if (prog && (pk.final_abcd || pk.final_efg)) c.final_comb++;
    for (int i = 0; i < 4; i++) {
        uint32_t mode = prog ? (pk.tex_modes >> (i * 5)) & 0x1F : 0;
        if (prog) c.modes[mode]++;
        else if (pk.ff[i][0] > 1) c.ffops[pk.ff[i][0] & 31]++;
        bool used = prog ? mode != 0 : pk.ff[i][0] > 1;
        if (!st.has[i]) continue;
        c.stage_tex[i]++;
        if (!used) c.stage_unused[i]++;
        const TextureDesc& d = st.desc[i];
        const FormatInfo& fi = Format(d.format);
        if (d.cube) c.cube++;
        if (d.depth > 1) c.vol++;
        if (d.format == 0x0B) c.p8++;
        if (fi.compressed) c.dxt++;
        if (d.linear) c.linear++;
        if (d.levels > 1) c.mipped++;
        if (d.levels > 1 && fi.compressed && ((d.width & 3) || (d.height & 3))) c.mips_dropped++;
        if (st.rt[i]) c.rt++;
        if (st.info[i].shadow) c.shadow++;
        if (st.wide[i] > 0) c.wide++;
        // a sampler of a kind the stage's texture is not (a cube read as 2D, ...)
        if (prog && used && st.img[i] && pk.tex[i].kind != TextureKind(d) && !st.rt[i]) c.dummy_kind_mismatch++;
        const auto& t = s.tss[size_t(i)];
        if (t[kTssMinFilter] == 3 || t[kTssMagFilter] == 3) c.aniso++;
        if (t[kTssMipLodBias]) {
            c.lodbias++;
            static uint32_t seen[8];
            for (uint32_t& v : seen) {
                if (v == t[kTssMipLodBias]) break;
                if (!v) {
                    v = t[kTssMipLodBias];
                    LOGI("census: stage %d lod bias %08X (%g), filters min %u mag %u mip %u, max mip level %u, format %02X %ux%u levels %u",
                         i, v, Bits(v), t[kTssMinFilter], t[kTssMagFilter], t[kTssMipFilter], t[kTssMaxMipLevel], d.format, d.width,
                         d.height, d.levels);
                    break;
                }
            }
        }
        if (d.format == 0x0B && !s.palettes[size_t(i)]) c.p8_nopal++;
        // the first few P8 stages: the palette and the combiners reading it
        static int p8_logged = 0;
        if (d.format == 0x0B && s.palettes[size_t(i)] && p8_logged < 3) {
            p8_logged++;
            uint32_t header = s.palettes[size_t(i)];
            const uint32_t* pal = static_cast<const uint32_t*>(kernel::HostPtr(mem::VirtualFromPhysical(kernel::R32(header + 4))));
            uint32_t colours = 256u >> (kernel::R32(header) >> 30), last = colours - 1;  // 256, 128, 64 or 32 entries
            LOGI("census: P8 stage %d %ux%u palette common %08X, %u colours: %08X %08X %08X %08X .. [%u] %08X [%u] %08X", i, d.width, d.height,
                 kernel::R32(header), colours, pal[0], pal[1], pal[2], pal[3], last / 2, pal[last / 2], last, pal[last]);
            LOGI("census: P8 draw combiners prog %u count %X modes %X final %08X %08X | in/out %08X/%08X %08X/%08X a %08X/%08X %08X/%08X",
                 pk.programmable, pk.count, pk.tex_modes, pk.final_abcd, pk.final_efg, pk.rgb_in[0], pk.rgb_out[0], pk.rgb_in[1], pk.rgb_out[1],
                 pk.a_in[0], pk.a_out[0], pk.a_in[1], pk.a_out[1]);
        }
    }
    if (Simple(s, kMAlphaTestEnable)) c.alphatest++;
    if (Simple(s, kMBlendEnable)) c.blend++;
    if (a.topology == Topology::Points) c.points++;
    if (a.topology == Topology::Lines) c.lines++;
    if (s.rs[kRsFogEnable]) c.fog++;
    if (s.rs[kRsSpecularEnable]) c.specular++;
    if (s.rs[kRsFillMode] == kFillWireframe) c.wire++;
}

void DekoBackend::LogCensus(double n) {
    Census& c = census_;
    auto f = [n](uint64_t v) { return double(v) / n; };
    LOGI("census: per frame dropped asm %.1f target %.1f shader %.1f vfmt %.1f | prog %.0f ff %.0f final %.0f | stage tex %.0f %.0f %.0f %.0f, "
         "unused %.0f %.0f %.0f %.0f | no desc %.1f, bad fmt %.1f (%X %X %X %X), decode fail %llu, kind mismatch %.1f",
         f(c.drop_asm), f(c.drop_target), f(c.drop_shader), f(c.drop_vfmt), f(c.prog), f(c.ff), f(c.final_comb), f(c.stage_tex[0]),
         f(c.stage_tex[1]), f(c.stage_tex[2]), f(c.stage_tex[3]), f(c.stage_unused[0]), f(c.stage_unused[1]), f(c.stage_unused[2]),
         f(c.stage_unused[3]), f(c.no_desc), f(c.bad_fmt), c.bad_formats[0] ? c.bad_formats[0] - 1 : 0,
         c.bad_formats[1] ? c.bad_formats[1] - 1 : 0, c.bad_formats[2] ? c.bad_formats[2] - 1 : 0, c.bad_formats[3] ? c.bad_formats[3] - 1 : 0,
         (unsigned long long)c.decode_fail, f(c.dummy_kind_mismatch));
    char modes[256] = "", ffops[256] = "";
    size_t m = 0, o = 0;
    for (int i = 0; i < 32; i++) {
        if (c.modes[i] && m < sizeof(modes) - 16) m += std::snprintf(modes + m, sizeof(modes) - m, " %X:%.0f", i, f(c.modes[i]));
        if (c.ffops[i] && o < sizeof(ffops) - 16) o += std::snprintf(ffops + o, sizeof(ffops) - o, " %d:%.0f", i, f(c.ffops[i]));
    }
    LOGI("census: feedback copies %.1f per frame, %.1f MB, sampled directly %.1f | zcull restarts %.1f", f(c.fb_copies), c.fb_mb / n,
         f(c.fb_direct), f(c.zcull_flips));
    if (guest_mem_)
        LOGI("census: zero copy per frame %.2f MB in place, %.2f MB copied, %.3f MB cleaned | copied ranges: %.0f not guest RAM or small, "
             "%.1f misaligned, %.0f changing",
             f(c.zc_bytes) / 1048576.0, f(c.zc_copied) / 1048576.0, f(c.zc_cleaned) / 1048576.0, f(c.zc_not_guest), f(c.zc_misaligned),
             f(c.zc_dynamic));
    LOGI("census: tex modes%s | ff ops%s | cube %.1f vol %.1f p8 %.1f dxt %.0f linear %.0f mipped %.0f (mips dropped %.1f) rt %.1f "
         "shadow %.1f wide %.1f p8 without palette %.1f | aniso %.0f lodbias %.0f | alphatest %.0f blend %.0f fog %.0f specular %.0f points %.1f lines %.1f wire %.1f",
         modes, ffops, f(c.cube), f(c.vol), f(c.p8), f(c.dxt), f(c.linear), f(c.mipped), f(c.mips_dropped), f(c.rt), f(c.shadow),
         f(c.wide), f(c.p8_nopal), f(c.aniso), f(c.lodbias), f(c.alphatest), f(c.blend), f(c.fog), f(c.specular), f(c.points), f(c.lines), f(c.wire));
    census_ = Census{};
}

// the async compiles: each second with CT_PERF_DIAG, the draws skipped and kept and the shaders pending; the worker's
// and the render thread's compiles every two seconds with the perf lines (without the diagnostics too)
void DekoBackend::LogAsyncShaders() {
    if (!passes_ || Ms(async_t_) < 1000.0) return;
    async_t_ = Clock::now();
    const AsyncDraws& d = async_;
    const uint32_t pending = shaders_.Pending();
    if (d.skipped || d.dependent || d.kept || pending) {
        char by[192] = "";
        size_t o = 0;
        for (int i = 0; i < 6 && o < sizeof(by) - 32; i++)
            if (d.kept_by[i]) o += std::snprintf(by + o, sizeof(by) - o, "%s%s %llu", o ? ", " : " (", kKeepReasons[i], (unsigned long long)d.kept_by[i]);
        if (o) std::snprintf(by + o, sizeof(by) - o, ")");
        LOGI("deko3d: async shaders: %llu draws skipped compiling, %llu after a skipped base pass | %llu kept, compiled blocking %.0f ms%s | "
             "%u shaders pending (vertex %zu, pixel %zu)",
             (unsigned long long)d.skipped, (unsigned long long)d.dependent, (unsigned long long)d.kept, d.sync_ms, by, pending,
             vpending_.size(), ppending_.size());
    }
    async_ = AsyncDraws{};
}

void DekoBackend::LogCpu() {
    Handle game = INVALID_HANDLE;
    for (const auto& t : kernel::Threads())
        if (t->id == 0x14) game = Handle(t->host_thread);
    auto report = [&](const char* name, Handle handle, ctdiag::CpuInterval& interval) {
        u64 ticks = 0;
        const u64 before = armGetSystemTick();
        const Result rc = handle ? svcGetInfo(&ticks, InfoType_ThreadTickCount, handle, UINT64_MAX) : 1;
        const u64 after = armGetSystemTick();
        const bool clock_ok = after >= before;
        const u64 uncertainty = clock_ok ? after - before : 0;
        const auto delta = interval.Take({handle, before + uncertainty / 2, ticks, frame_, uncertainty,
                                          R_SUCCEEDED(rc) && clock_ok});
        const u64 frequency = armGetSystemTickFreq();
        const double ms = 1000.0 / double(frequency);
        const double cpu = delta.valid ? double(delta.cpu) * ms / double(delta.frames) : -1;
        const double wall = delta.valid ? double(delta.wall) * ms / double(delta.frames) : -1;
        const double percent = delta.valid ? 100.0 * double(delta.cpu) / double(delta.wall) : -1;
        LOGI("deko3d: CPU service %s valid=%d rc=%X cpu_ms_per_frame=%.3f wall_ms_per_frame=%.3f cpu_pct=%.2f "
             "frames=%llu cpu_ticks=%llu wall_ticks=%llu tick_hz=%llu end_ticks=%llu query_us=%.2f",
             name, int(delta.valid), rc, cpu, wall, percent, (unsigned long long)delta.frames,
             (unsigned long long)delta.cpu, (unsigned long long)delta.wall, (unsigned long long)frequency,
             (unsigned long long)(before + uncertainty / 2), clock_ok ? uncertainty * ms * 1000 : -1);
    };
    report("game_14", game, cpu_game_);
    report("render", CUR_THREAD_HANDLE, cpu_render_);
}

void DekoBackend::LogPerf() {
    double el = Ms(perf_t_);
    if (el < 2000.0) return;
    static uint64_t last_frame = 0;
    double n = double(frame_ - last_frame);
    last_frame = frame_;
    if (n <= 0) return;
#ifdef XBE_LOG_INFO_BATCH
    logx::InfoBatch report;
#endif
    if (cpu_diag_ && !roi_) LogCpu();
    double title_wait = wait_ns_.exchange(0) / 1e6 / n;
    if (!roi_) {
        LOGI("deko3d: draw parts per frame: assemble %.2f ms, textures %.2f ms, constants %.2f ms, geometry %.2f ms",
             perf_.assemble / n, perf_.bind / n, perf_.consts / n, perf_.geometry / n);
        LOGI("deko3d: %.1f fps | per frame: %.0f draws %.2f ms, present %.2f ms, gpu wait %.2f ms (title %.2f), %.1f syncs %.2f ms, "
             "%.1f tex uploads %.2f ms, %.2f MB upload, %.1f barriers | %llu shaders %.0f ms, %zu targets %zu textures",
             n * 1000.0 / el, perf_.draws / n, perf_.draw / n, perf_.present / n, perf_.wait / n, title_wait, perf_.syncs / n, perf_.sync / n,
             perf_.texups / n, perf_.texup / n, perf_.upload / n / 1048576.0, perf_.barriers / n, (unsigned long long)perf_.compiles,
             perf_.compile, targets_.size(), textures_.size());
        LOGI("deko3d: constant uploads %.1f runs %.1f KB per frame",
             perf_.constant_runs / n, perf_.constant_bytes / n / 1024.0);
        if (light_barriers_) LOGI("deko3d: %.1f light barriers per frame", perf_.light_barriers / n);
    }
    {
        ShaderCache::Stats w = shaders_.TakeStats();
        if (w.worker || w.sync || w.waits || w.failed)
            LOGI("deko3d: shader compiles: worker %u in %.0f ms | render thread %u blocking in %.0f ms, %u waits for the worker %.0f ms | "
                 "%u failed, %u pending%s",
                 w.worker, w.worker_ms, w.sync, w.sync_ms, w.waits, w.wait_ms, w.failed, shaders_.Pending(),
                 w.heap_peak ? (" | heap held by a compile up to " + std::to_string(w.heap_peak >> 10) + " KB").c_str() : "");
    }
    // frame times (present to present) as percentiles, the GPU's time per frame, and with the render thread the
    // title's capture and wait per frame
    if (!intervals_.empty()) {
        std::sort(intervals_.begin(), intervals_.end());
        auto pct = [&](double p) { return intervals_[std::min(intervals_.size() - 1, size_t(p * intervals_.size()))]; };
        size_t slow = size_t(intervals_.end() - std::upper_bound(intervals_.begin(), intervals_.end(), 17.5f));
        if (!roi_) LOGI("deko3d: resolution %ux%u (%.3f)", uint32_t(std::lround(HostW(guest_w_) * dyn_)), uint32_t(std::lround(HostH(guest_h_) * dyn_)), dyn_);
        // the title's thread: its frame less its waits for the render thread and the GPU
        double capture = g_perf_capture_ns.exchange(0) / n / 1e6, rt_wait = g_perf_wait_ns.exchange(0) / n / 1e6;
        if (!roi_) LOGI("deko3d: frame ms p50 %.2f p90 %.2f p99 %.2f max %.2f, %zu of %zu over 17.5 | gpu %.2f ms | title busy %.2f ms (capture %.2f), "
             "waits render thread %.2f gpu %.2f",
             pct(0.5), pct(0.9), pct(0.99), intervals_.back(), slow, intervals_.size(), gpu_frames_ ? gpu_ms_ / gpu_frames_ : 0.0,
             el / n - rt_wait - title_wait, capture, rt_wait, title_wait);
        if (roi_) {
            // Service counters, not sampling: no guest suspension or stack walking.
            u64 render_ticks = 0, game_ticks = 0;
            Result render_rc = svcGetInfo(&render_ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX);
            for (const auto& t : kernel::Threads()) {
                if (t->id == 0x14 && t->host_thread != roi_game_handle_) {
                    roi_game_handle_ = Handle(t->host_thread);
                    roi_game_ticks_ = 0;
                }
            }
            Result game_rc = roi_game_handle_ ? svcGetInfo(&game_ticks, InfoType_ThreadTickCount, roi_game_handle_, UINT64_MAX) : 1;
            const double tick_ms = 1000.0 / double(armGetSystemTickFreq()) / n;
            const double render_cpu = R_SUCCEEDED(render_rc) && roi_render_ticks_ && render_ticks >= roi_render_ticks_
                ? (render_ticks - roi_render_ticks_) * tick_ms : -1;
            const double game_cpu = R_SUCCEEDED(game_rc) && roi_game_ticks_ && game_ticks >= roi_game_ticks_
                ? (game_ticks - roi_game_ticks_) * tick_ms : -1;
            roi_render_ticks_ = R_SUCCEEDED(render_rc) ? render_ticks : 0;
            roi_game_ticks_ = R_SUCCEEDED(game_rc) ? game_ticks : 0;
            LOGI("ROI_CPU: window=%u render_cpu_ms=%.2f guest_14_cpu_ms=%.2f (-1 unavailable)", roi_window_, render_cpu, game_cpu);
            const bool settle = roi_window_ == 0 && roi_samples_ < 2;
            LOGI("ROI: window=%u draw_fast=%u res=%ux%u state=%s frames=%.0f elapsed_ms=%.1f fps=%.2f p50_ms=%.2f p90_ms=%.2f p99_ms=%.2f over17_5=%zu gpu_ms=%.2f gpu_frames=%u title_active_wall_ms=%.2f capture_ms=%.2f record_ms=%.2f rt_wait_ms=%.2f gpu_wait_ms=%.2f draws=%.0f upload_mb=%.3f shaders=%llu compile_ms=%.2f",
                 roi_window_, unsigned(draw_fast_), uint32_t(std::lround(HostW(guest_w_) * dyn_)), uint32_t(std::lround(HostH(guest_h_) * dyn_)),
                 settle ? "settle" : "measure", n, el, n * 1000 / el, pct(0.5), pct(0.9), pct(0.99), slow,
                 gpu_frames_ ? gpu_ms_ / gpu_frames_ : 0, gpu_frames_, el / n - rt_wait - title_wait,
                 capture, perf_.draw / n, rt_wait, title_wait, perf_.draws / n, perf_.upload / n / 1048576.,
                 (unsigned long long)perf_.compiles, perf_.compile);
            LOGI("ROI: parts_ms assemble=%.2f textures=%.2f constants=%.2f geometry=%.2f present=%.2f sync=%.2f tex_upload=%.2f",
                 perf_.assemble/n, perf_.bind/n, perf_.consts/n, perf_.geometry/n, perf_.present/n, perf_.sync/n, perf_.texup/n);
            LOGI("ROI_DRAW: draw_fast=%u state_checks=%.0f state_emits=%.0f sampler_hits=%.0f", unsigned(draw_fast_),
                 perf_.state_checks/n, perf_.state_emits/n, perf_.sampler_hits/n);
            LOGI("ROI_WAIT: readback_ms=%.2f resource_ms=%.2f fence_ms=%.2f flush_ms=%.2f copy_ms=%.2f next_frame_ms=%.2f waits=%.1f blocking_readbacks=%.1f late_readbacks=%.1f",
                 g_perf_wait_kind_ns[0].exchange(0)/n/1e6, g_perf_wait_kind_ns[1].exchange(0)/n/1e6,
                 g_perf_wait_kind_ns[2].exchange(0)/n/1e6, g_perf_wait_kind_ns[3].exchange(0)/n/1e6,
                 g_perf_wait_kind_ns[4].exchange(0)/n/1e6, g_perf_wait_kind_ns[5].exchange(0)/n/1e6,
                 g_perf_waits.exchange(0)/n, g_perf_sync_block.exchange(0)/n, g_perf_sync_late.exchange(0)/n);
            if (!settle) {
                roi_elapsed_ += el; roi_frames_ += n; roi_gpu_ += gpu_ms_; roi_gpu_frames_ += gpu_frames_;
                roi_capture_ += capture * n; roi_record_ += perf_.draw;
            }
        }
        intervals_.clear();
    }
    if ((diag_ || roi_ || passes_) && gpu_frames_) {
        std::vector<std::pair<double, uint64_t>> passes;
        for (auto& [label, ms] : pass_ms_) passes.push_back({ms / gpu_frames_, label});
        std::sort(passes.rbegin(), passes.rend());
        char line[512] = {};
        size_t o = 0;
        for (size_t i = 0; i < passes.size() && i < (roi_ ? 5u : 10u) && o < sizeof(line) - 48; i++) {
            uint64_t l = passes[i].second;
            if (l == 1) o += std::snprintf(line + o, sizeof(line) - o, " present %.2f", passes[i].first);
            else if (l == 2) o += std::snprintf(line + o, sizeof(line) - o, " feedback-copy %.2f", passes[i].first);
            else if (l == 3) o += std::snprintf(line + o, sizeof(line) - o, " fullscreen-draw %.2f", passes[i].first);
            else if (l == 5) o += std::snprintf(line + o, sizeof(line) - o, " display-wait %.2f", passes[i].first);
            else
                o += std::snprintf(line + o, sizeof(line) - o, " %ux%u%s%s%s %.2f", uint32_t(l >> 32), uint32_t(l >> 16) & 0xFFFF,
                                   l & 4 ? "*" : "", l & 2 ? "+z" : "", l & 8 ? "(z only)" : "", passes[i].first);
        }
        LOGI("deko3d: gpu ms per frame by target (* scaled):%s", line);
    }
    if (shader_frames_) {
        // the timed frames' costliest pixel shaders, ms per frame, then forgotten
        std::vector<std::pair<double, uint64_t>> top;
        double all = 0;
        for (auto& [label, t] : shader_ms_) top.push_back({t.ms / shader_frames_, label}), all += t.ms / shader_frames_;
        std::sort(top.rbegin(), top.rend());
        LOGI("deko3d: gpu ms per frame by pixel shader, %u frames, %.2f ms in %zu shaders:", shader_frames_, all, top.size());
        for (size_t i = 0; i < top.size() && i < 12; i++)
            LOGI("deko3d:   %.2f ms %u draws %016llX %s", top[i].first, shader_ms_[top[i].second].draws / shader_frames_,
                 (unsigned long long)top[i].second, shader_what_[top[i].second].c_str());
        shader_ms_.clear();
        shader_frames_ = 0;
        if (shader_what_.size() > 4096) shader_what_.clear();
    }
    pass_ms_.clear();
    if (diag_) LogCensus(n);
    else census_ = Census{};
    gpu_ms_ = 0;
    gpu_frames_ = 0;
    perf_ = Perf{};
#ifdef CT_ROI_BUILD
    if (roi_ && ++roi_samples_ >= 10) {
        if (roi_frames_ > 0) LOGI("ROI_SUMMARY: window=%u draw_fast=%u res=%s frames=%.0f fps=%.2f gpu_ms=%.2f capture_ms=%.2f record_ms=%.2f",
            roi_window_, unsigned(draw_fast_), "1280x720", roi_frames_, roi_frames_ * 1000 / roi_elapsed_,
            roi_gpu_frames_ ? roi_gpu_ / roi_gpu_frames_ : 0, roi_capture_ / roi_frames_, roi_record_ / roi_frames_);
        ++roi_window_; roi_samples_ = 0;
        roi_elapsed_ = roi_frames_ = roi_gpu_ = roi_gpu_frames_ = roi_capture_ = roi_record_ = 0;
        LOGI("ROI: window=%u draw_fast=%u fixed 1280x720", roi_window_, unsigned(draw_fast_));
    }
#endif
    perf_t_ = Clock::now();
}

}  // namespace

std::unique_ptr<Backend> CreateBackend() { return std::make_unique<DekoBackend>(); }

// until the GPU has drawn present number n, counted from 0; the title's D3D thread
void WaitGpuFrame(uint64_t n) {
    if (g_self) g_self->WaitFrame(n);
}

bool GpuFrameDone(uint64_t n) { return !g_self || g_self->FrameDone(n); }

bool ZeroCopyActive() { return g_self && g_self->ZeroCopy(); }

uint64_t InPlaceFrame(uint32_t va) { return g_self ? g_self->InPlaceFrame(va) : 0; }

bool FrameReadInPlace(uint64_t n) { return g_self && g_self->FrameReadInPlace(n); }

void ShutdownForExit() {
    if (g_self) g_self->ShutdownForExit();
}

}  // namespace gpu
