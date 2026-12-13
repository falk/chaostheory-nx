// Direct3D 8 (XDK 5849) entry points the title calls, implemented on the host renderer.
// Resource creation, locking and the XG helpers stay recompiled: they only manage memory.
#ifdef __SWITCH__
#include <arm_neon.h>
extern "C" {
#include <switch/kernel/mutex.h>  // libnx's Mutex (DeviceLock)
}
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "app/app.h"
#include "common/menu.h"
#include "common/options.h"
#include "core/diag.h"
#include "d3d/const_dirty.h"
#include "d3d/gpu_frame.h"
#include "d3d/occlusion.h"
#include "d3d/resource_refs.h"
#include "d3d/same_bytes.h"
#include "gpu/backend.h"
#include "gpu/texture.h"
#include "gpu/vertex.h"
#include "kernel/kernel.h"
#include "xdk/d3d8.h"
#include "xdk/hle.h"
#include "xdk/layout.h"

using namespace kernel;

namespace dispatch {
bool InCode(uint32_t va);  // cpu/dispatch.cpp
}

// configs written before the SDK knew the name
#ifndef SYM_D3DDevice_BeginPush
#define SYM_D3DDevice_BeginPush FFFFFE00
#define HAS_D3DDevice_BeginPush 0
#endif
#ifndef SYM_D3DDevice_EndPush
#define SYM_D3DDevice_EndPush FFFFFE01
#define HAS_D3DDevice_EndPush 0
#endif
#ifndef SYM_D3DDevice_SetPalette
#define SYM_D3DDevice_SetPalette FFFFFE02
#define HAS_D3DDevice_SetPalette 0
#endif

#ifndef HAS_D3D_FvfShader
#define HAS_D3D_FvfShader 0
#endif

namespace gpu {
std::atomic<uint64_t> g_const_dirty{~0ull};
std::atomic<uint64_t> g_state_dirty[kStateWords];
const bool g_state_dirty_init = (MarkAllState(), true);
}

namespace d3d {

namespace {

// A/B switch: 0 draws on the title's thread, as before
#ifndef XBE_RENDER_THREAD
#define XBE_RENDER_THREAD 1
#endif
constexpr bool kRenderThread = XBE_RENDER_THREAD;

// D3D globals of this build
constexpr uint32_t kDevice = SYM(D3D_Device);        // the static CDevice, g_pDevice points at it
constexpr uint32_t kDevicePtr = SYM(D3D_pDevice);
constexpr uint32_t kIndexData = SYM(D3D_IndexData);  // index data base the inline draws read
constexpr uint32_t kDirtyFlags = SYM(D3D_DirtyFlags);
constexpr uint32_t kTextureState = SYM(D3D_DeferredTextureState);  // [4][32]
constexpr uint32_t kRenderState = SYM(D3D_RenderState);            // [166]
constexpr uint32_t kStreams = SYM(D3D_Streams);                    // [16] stride, offset, buffer
constexpr uint32_t kSimpleEncode = SYM(D3D_SimpleRenderStateEncode);

// CDevice fields mirrored so the recompiled getters and resource code see what the XDK would
constexpr uint32_t kDevPush = XDK_CDevice_Push;
constexpr uint32_t kDevThreshold = XDK_CDevice_PushThreshold;
constexpr uint32_t kDevBaseVertex = XDK_CDevice_BaseVertex;
constexpr uint32_t kDevIndexBuffer = XDK_CDevice_IndexBuffer;
constexpr uint32_t kDevTextures = XDK_CDevice_Textures;
constexpr uint32_t kDevRenderTarget = XDK_CDevice_RenderTarget;
constexpr uint32_t kDevDepth = XDK_CDevice_Depth;
constexpr uint32_t kDevSwapCount = XDK_CDevice_SwapCount;
constexpr uint32_t kDevBackBuffer = XDK_CDevice_BackBuffer;
constexpr uint32_t kDevFrontBuffer = XDK_CDevice_FrontBuffer;
constexpr uint32_t kDevZScale = XDK_CDevice_ZScale;
constexpr uint32_t kDevSuperX = XDK_CDevice_SuperSampleX;
constexpr uint32_t kDevSuperY = XDK_CDevice_SuperSampleY;
constexpr uint32_t kDevTransforms = XDK_CDevice_Transforms;
constexpr uint32_t kDevPalettes = XDK_CDevice_Palettes;
constexpr uint32_t kStageStates = XDK_TextureState_Stage;
constexpr uint32_t kStreamSize = XDK_Stream_Size;

// D3DResource, D3DPixelContainer and D3DSurface fields
constexpr uint32_t kResCommon = 0;  // reference counts and type
constexpr uint32_t kResData = 4;
constexpr uint32_t kResLock = 8;
constexpr uint32_t kContainerFormat = 12;
constexpr uint32_t kContainerSize = 16;
constexpr uint32_t kSurfaceParent = 0x14;
constexpr uint32_t kSurfaceBytes = 24;
constexpr uint32_t kHeaderBytes = 20;  // a header without the surface parent

// Common: the device's references in bits 19 to 22, the type in bits 16 to 18
constexpr uint32_t kInternalRefs = 0x780000;
constexpr uint32_t kTitleRefs = 0xFFFF;  // the title's references
constexpr uint32_t kInternalRef = 0x80000;
constexpr uint32_t kTypeMask = 0x70000;
constexpr uint32_t kTypeTexture = 0x40000;
constexpr uint32_t kTypeSurface = 0x50000;

constexpr uint32_t kVsConstants = 192;  // hardware vertex constant registers
constexpr uint32_t kPsConstants = 16;

gpu::State g_state;
std::unique_ptr<gpu::Backend> g_backend;

// The device's lock, which every entry point takes. In a mission one thread makes every call, a few thousand a frame,
// and std::recursive_mutex's round trip (pthread, newlib's recursive lock, rmutex, mutex: two exclusive pairs and four
// calls) cost 0.3 to 0.45 ms a frame. Here a re-entry is a compare and an add, and the outermost lock and unlock are
// one libnx mutexLock and mutexUnlock: an exclusive pair each, svcArbitrateLock only when another thread holds it, so
// a waiter lends the holder its priority as the kernel mutex always did. The owner word equals a thread's own tag only
// while that thread holds the mutex, so a relaxed read of it decides re-entry; the count is the holder's alone.
#ifdef __SWITCH__
class DeviceLock {
public:
    void lock() {
        uintptr_t me = Self();
        if (owner_.load(std::memory_order_relaxed) == me) {
            ++depth_;
            return;
        }
        mutexLock(&m_);
        owner_.store(me, std::memory_order_relaxed);
        depth_ = 1;
    }
    void unlock() {
        if (--depth_) return;
        owner_.store(0, std::memory_order_relaxed);
        mutexUnlock(&m_);
    }

private:
    // each Horizon thread has its own TLS block: its address names the thread without a call
    static uintptr_t Self() {
        uintptr_t tls;
        __asm__("mrs %x0, tpidrro_el0" : "=r"(tls));
        return tls;
    }
    Mutex m_ = 0;
    std::atomic<uintptr_t> owner_{0};
    uint32_t depth_ = 0;
};
#else
using DeviceLock = std::recursive_mutex;
#endif
DeviceLock g_lock;

// a field of g_state written, for the render thread (const_dirty.h)
template <typename T>
void Mark(const T& field) { gpu::MarkField(g_state, field); }

// The shaders by handle, and in front of each map the last ones its Set call found: the map's hash (a division) and
// bucket walk were a third of SetPixelShader, hundreds of selects a frame. The maps' elements stay put until erased;
// the Delete calls empty the caches.
template <typename T>
struct ShaderMap {
    std::unordered_map<uint32_t, std::shared_ptr<T>> map;
    struct Recent {
        uint32_t handle = 0;
        const std::shared_ptr<T>* shader = nullptr;
    };
    std::array<Recent, 64> recent{};
    const std::shared_ptr<T>* Find(uint32_t h) {
        Recent& r = recent[(h >> 4) & 63];
        if (r.handle == h && r.shader) return r.shader;
        auto it = map.find(h);
        if (it == map.end()) return nullptr;
        r = {h, &it->second};
        return r.shader;
    }
};
ShaderMap<gpu::VertexShader> g_vs;
ShaderMap<gpu::PixelShader> g_ps;

// The bound shader is replaced only by another one: a select of the bound one changes no reference count (emptied and
// set again, as before, it took two atomics on a count the render thread changes too). Chaos Theory's missions select
// another shader at most once a draw; the render thread's side of this (render_thread.cpp) is the larger part.
template <typename T>
void Bind(std::shared_ptr<T>& to, const std::shared_ptr<T>* from) {
    if (!from) {
        to.reset();
    } else if (to != *from) {
        to = *from;
    }
}
std::array<uint32_t, 3> g_buffers{};  // front, back surfaces
uint32_t g_buffer_count = 2;
uint32_t g_depth = 0;
uint32_t g_scratch_push = 0;
uint32_t g_scratch_size = 0;
std::atomic<uint32_t> g_walk{0};  // first scratch command not read yet; read unlocked by FlushImmediate

uint32_t Dev(uint32_t off) { return R32(kDevice + off); }
void SetDev(uint32_t off, uint32_t v) { W32(kDevice + off, v); }

// The device's own references: a count in bits 19 to 22 of the resource's first dword. A surface's first one
// also holds its parent. The library's functions do it when the image has them, inlined ones are done here.
void AddRef(X86Context& ctx, uint32_t res) {
    if (!res) return;
#if HAS_D3D_InternalAddRef
#ifdef CT_IMAGE_SC3
    if constexpr (SYM(D3D_InternalAddRef) == 0x00425080u && !hle::Find("D3D_InternalAddRef").mapped) {
        AddRefSC3(ctx, g_base, res);
        return;
    }
#endif
    GUEST_CALL(D3D_InternalAddRef, ctx, {res});
#else
    (void)ctx;
    uint32_t common = R32(res + kResCommon);
    bool surface = (common & kTypeMask) == kTypeSurface;
    if (!(common & kInternalRefs) && surface) {
        if (uint32_t parent = R32(res + kSurfaceParent)) W32(parent, R32(parent) + kInternalRef);
    }
    W32(res, R32(res) + kInternalRef);
#endif
}
void Release(X86Context& ctx, uint32_t res) {
    if (!res) return;
#if HAS_D3D_InternalRelease
    if (TryReleaseHeld(ctx, g_base, res, SYM(D3D_InternalRelease))) return;
    GUEST_CALL(D3D_InternalRelease, ctx, {res});
#else
    (void)ctx;
    // the library frees a resource nothing holds any more; without its function the memory stays
    auto drop = [](uint32_t r) {
        W32(r, R32(r) - kInternalRef);
        bool unheld = !(R32(r) & (kInternalRefs | kTitleRefs));
        if (unheld) LOG_FIRST(8, "d3d: resource %08X is not freed, the image has no D3D_InternalRelease", r);
    };
    uint32_t common = R32(res + kResCommon);
    bool surface = (common & kTypeMask) == kTypeSurface;
    if ((common & kInternalRefs) == kInternalRef && surface) {
        if (uint32_t parent = R32(res + kSurfaceParent)) drop(parent);
    }
    drop(res);
#endif
}

void Walk(uint32_t end);

// Vertices a title pushes between Begin and End by hand are drawn when the push buffer is read; read it before a
// state change, so they draw with the state they were pushed under (Burnout 3's post process does this)
void FlushImmediate() {
    // nothing pushed since the last walk: Walk would only store the same end, skip the lock
    if (Dev(kDevPush) == g_walk.load(std::memory_order_relaxed)) return;
    std::lock_guard<DeviceLock> lock(g_lock);
    Walk(Dev(kDevPush));
}

// Hardware commands a caller still pushes go to a scratch buffer, rewound at every request once Walk has read it
uint32_t ScratchPush(uint32_t bytes = 0) {
    Walk(Dev(kDevPush));
    uint32_t need = std::max<uint32_t>(0x10000, (bytes + 0x1FFF) & ~0xFFFu);
    if (need > g_scratch_size) {
        if (g_scratch_push) mem::FreeContiguous(g_scratch_push);
        g_scratch_push = mem::AllocContiguous(need, 0, 0xFFFFFFFF, 0x1000);
        g_scratch_size = need;
    }
    SetDev(kDevPush, g_scratch_push);
    SetDev(kDevThreshold, g_scratch_push + g_scratch_size - 0x1000);
    g_walk = g_scratch_push;
    return g_scratch_push;
}

gpu::Surface SurfaceOf(uint32_t header) {
    gpu::Surface s;
    s.header = header;
    if (header) {
        s.data = R32(header + kResData);
        s.format = R32(header + kContainerFormat);
        s.size = R32(header + kContainerSize);
    }
    return s;
}

uint32_t NewSurface(uint32_t w, uint32_t h, uint32_t fmt, uint32_t bpp) {
    uint32_t pitch = (w * bpp + 63) & ~63u;
    uint32_t data = mem::AllocContiguous(pitch * h, 0, 0xFFFFFFFF, 0x1000);
    uint32_t hdr = mem::AllocSystem(kSurfaceBytes);
    W32(hdr + kResCommon, 0x000D0001);  // surface, one reference, one internal reference held by the device
    W32(hdr + kResData, mem::PhysicalFromVirtual(data));
    W32(hdr + kResLock, 0);
    W32(hdr + kContainerFormat, 0x00010021 | (fmt << 8));  // dma A, 2D, one level
    W32(hdr + kContainerSize, (w - 1) | (h - 1) << 12 | (pitch / 64 - 1) << 24);
    W32(hdr + kSurfaceParent, 0);
    return hdr;
}

// Guest inline setters write deferred states without going through the device. Check each range on every
// draw under the device lock. All five ranges mark pieces in the same word, so publish their union once.
constexpr size_t kDeferredWord = offsetof(gpu::State, rs) / (64 * gpu::kStatePiece);

template <size_t Offset, size_t Bytes>
inline uint64_t CopyRange(void* dst, const void* src) {
    constexpr size_t first = Offset / gpu::kStatePiece, last = (Offset + Bytes - 1) / gpu::kStatePiece;
    static_assert(first / 64 == kDeferredWord && last / 64 == kDeferredWord);
    constexpr uint64_t bits = (~0ull << (first % 64)) & (~0ull >> (63 - last % 64));
    std::memcpy(dst, src, Bytes);
    return bits;
}

template <size_t Offset, size_t Bytes>
inline uint64_t SyncRange(void* dst, const void* src) {
    return SameBytes(dst, src, Bytes) ? 0 : CopyRange<Offset, Bytes>(dst, src);
}

constexpr size_t kStageBytes = gpu::kTssBumpEnvMat00 * 4;

#ifdef __SWITCH__
static_assert(kStageBytes == 88);

template <size_t Stage>
inline uint32x4_t StageDifference() {
    auto dst = reinterpret_cast<const uint8_t*>(g_state.tss[Stage].data());
    auto src = static_cast<const uint8_t*>(HostPtr(kTextureState + Stage * kStageStates * 4));
    auto diff = [&](unsigned i) { return veorq_u8(vld1q_u8(dst + i), vld1q_u8(src + i)); };
    // Overlap the last eight bytes so the last load ends exactly at the boundary.
    auto a = vorrq_u8(diff(0), diff(16));
    auto b = vorrq_u8(diff(32), diff(48));
    auto c = vorrq_u8(diff(64), diff(72));
    return vreinterpretq_u32_u8(vorrq_u8(vorrq_u8(a, b), c));
}

template <size_t Stage>
inline uint64_t CopyStage() {
    constexpr size_t offset = offsetof(gpu::State, tss) + Stage * sizeof(g_state.tss[0]);
    return CopyRange<offset, kStageBytes>(g_state.tss[Stage].data(), HostPtr(kTextureState + Stage * kStageStates * 4));
}
#else
template <size_t Stage>
inline uint64_t SyncStage() {
    constexpr size_t offset = offsetof(gpu::State, tss) + Stage * sizeof(g_state.tss[0]);
    return SyncRange<offset, gpu::kTssBumpEnvMat00 * 4>(g_state.tss[Stage].data(),
                                                        HostPtr(kTextureState + Stage * kStageStates * 4));
}
#endif

void SyncDeferred() {
    constexpr size_t offset = offsetof(gpu::State, rs) + gpu::kRsDeferredFirst * 4;
    uint64_t dirty = SyncRange<offset, (gpu::kRsComplexFirst - gpu::kRsDeferredFirst) * 4>(
        g_state.rs.data() + gpu::kRsDeferredFirst, HostPtr(kRenderState + gpu::kRsDeferredFirst * 4));
#ifdef __SWITCH__
    // Pairwise maxima reduce each stage to one lane. Move all four change flags
    // to the CPU together so each stage can still be copied independently.
    auto lo = vpmaxq_u32(StageDifference<0>(), StageDifference<1>());
    auto hi = vpmaxq_u32(StageDifference<2>(), StageDifference<3>());
    auto changed = vcgtq_u32(vpmaxq_u32(lo, hi), vdupq_n_u32(0));
    uint64_t flags = vget_lane_u64(vreinterpret_u64_u16(vmovn_u32(changed)), 0);
    if (flags & 1) dirty |= CopyStage<0>();
    if (flags & (1ull << 16)) dirty |= CopyStage<1>();
    if (flags & (1ull << 32)) dirty |= CopyStage<2>();
    if (flags & (1ull << 48)) dirty |= CopyStage<3>();
#else
    dirty |= SyncStage<0>();
    dirty |= SyncStage<1>();
    dirty |= SyncStage<2>();
    dirty |= SyncStage<3>();
#endif
    if (dirty) gpu::SetBits(gpu::g_state_dirty[kDeferredWord], dirty);
}

// The game fogs its world with linear table fog (0x16FAB0), its vertex programs give the distance as
// oFog = min(clip z, c[18].z). The frame's latest fogged program draw tells ambient occlusion how thick it is
constexpr uint32_t kFogLinear = 3;
constexpr uint32_t kFogLimit = 18;  // c[18].z, the farthest fog distance

struct Fog {
    float start = 0;
    float end = 0;
    float limit = 0;
    uint32_t colour = 0;  // ARGB
};
Fog g_fog;

float StateFloat(uint32_t rs) {
    float f;
    std::memcpy(&f, &g_state.rs[rs], 4);
    return f;
}

void LatchFog() {
    bool program = (g_state.vs_handle & 1) != 0;
    if (!program || !g_state.rs[gpu::kRsFogEnable] || g_state.rs[gpu::kRsFogTableMode] != kFogLinear) return;
    g_fog = {StateFloat(gpu::kRsFogStart), StateFloat(gpu::kRsFogEnd), g_state.vsc[kFogLimit][2],
             g_state.rs[gpu::kRsFogColor]};
}

// fog amount at view depth z: min(saturate(slope * z + offset), most)
struct FogFade {
    float slope = 0;
    float offset = 0;
    float most = 0;
};

// m: the camera to screen matrix, clip z = m[10] * view z + m[14]
FogFade FogOverDepth(const float* m) {
    float range = g_fog.end - g_fog.start;
    if (range <= 0) return {};
    float most = std::clamp((g_fog.limit - g_fog.start) / range, 0.0f, 1.0f);
    return {m[10] / range, (m[14] - g_fog.start) / range, most};
}

// one channel of an ARGB colour, 0 to 1
float Channel(uint32_t argb, uint32_t shift) { return float((argb >> shift) & 0xFF) / 255.0f; }

float ZScale(const gpu::Surface& zs) {
    uint32_t f = zs.header ? (zs.format >> 8) & 0xFF : 0x2E;
    return f == 0x2C || f == 0x30 ? 65535.0f : 16777215.0f;
}

float g_view_scale = 1.0f;
float g_near_depth = 0.0f;

// c-38 and c-37 hold the viewport scale and offset, as D3D_GetViewportOffsetAndScale computes them.
// The scale's unused w carries NearDepth's plane to the host shaders
constexpr uint32_t kViewportScale = 58;
constexpr uint32_t kViewportOffset = 59;

bool g_own_constants = false;  // D3DSCM_NORESERVEDCONSTANTS: c-38 and c-37 are the title's

void UpdateViewportConstants() {
    auto& v = g_state.viewport;
    g_state.zscale = ZScale(g_state.zs);
    Mark(g_state.zscale);
    if (!g_own_constants) {
        float hw = v.w * 0.5f;
        float hh = v.h * 0.5f;
        g_state.vsc[kViewportScale] = {hw * g_view_scale, -hh * g_view_scale, (v.max_z - v.min_z) * g_state.zscale,
                                         g_near_depth};
        float x = v.x + g_state.ss_offset_x + hw;
        float y = v.y + g_state.ss_offset_y + hh;
        g_state.vsc[kViewportOffset] = {x, y, v.min_z * g_state.zscale, 0};
        gpu::MarkConstants(g_state, &g_state.vsc[kViewportScale], 2 * sizeof(g_state.vsc[0]));
    }
    // the viewport as the library's SetViewport stores it, for inlined readers
    if (XDK_CDevice_Viewport != xdk::kUnknown) {
        uint32_t p = kDevice + XDK_CDevice_Viewport;
        W32(p, v.x);
        W32(p + 4, v.y);
        W32(p + 8, v.w);
        W32(p + 12, v.h);
        std::memcpy(HostPtr(p + 16), &v.min_z, 4);
        std::memcpy(HostPtr(p + 20), &v.max_z, 4);
    }
}

void SetComplex(uint32_t rs, uint32_t v) {
    g_state.rs[rs] = v;
    Mark(g_state.rs[rs]);
    W32(kRenderState + rs * 4, v);
}

// The library's default render and texture stage states; its pushes land in the scratch buffer
void ApplyDefaultStates(X86Context& ctx) {
#if HAS_D3D_InitDefaultState
    GUEST_CALL(D3D_InitDefaultState, ctx, {});
#else
    (void)ctx;
    LOG_FIRST(1, "d3d: the image has no D3D_InitDefaultState, default states were not applied");
#endif
}

}  // namespace

gpu::State& State() { return g_state; }

// draws grow about the viewport's centre, depth stays
void ViewScale(float xy) {
    std::lock_guard<DeviceLock> lock(g_lock);
    g_view_scale = xy;
    UpdateViewportConstants();
}

// draws keep what lies nearer than the plane at this view depth (0 off), in order, in front of what lies past it
void NearDepth(float plane) {
    std::lock_guard<DeviceLock> lock(g_lock);
    g_near_depth = plane;
    UpdateViewportConstants();
}

// sent as p: 1 / the projection's x and y scale, its x and y centre, then view z = p[4] / (ndc depth - p[5]),
// then p[6]: 1 for GTAO, 0 for SSAO, then the fog already drawn: min(saturate(p[8] * view z + p[9]), p[10]),
// then its colour p[12] to p[14]
void Occlusion(const float* m, bool gtao) {
    std::lock_guard<DeviceLock> lock(g_lock);
    bool perspective = m[11] == 1.0f && m[15] == 0.0f;
    if (!g_backend || !perspective || !m[0] || !m[5]) return;
    float mode = gtao ? 1.0f : 0.0f;
    FogFade fog = FogOverDepth(m);
    uint32_t colour = g_fog.colour;
    const float p[4 * gpu::kOcclusionRects] = {1 / m[0], 1 / m[5], m[8], m[9], m[14], m[10], mode, 0,
                                               fog.slope, fog.offset, fog.most, 0,
                                               Channel(colour, 16), Channel(colour, 8), Channel(colour, 0), 0};
    const uint8_t* rects = reinterpret_cast<const uint8_t*>(p);
    g_backend->Clear(g_state, gpu::kOcclusionRects, rects, gpu::kClearOcclusion, 0, 0, 0);
}

}  // namespace d3d

using namespace d3d;

// device

namespace {
// D3DPRESENT_PARAMETERS fields
constexpr uint32_t kPpWidth = 0;
constexpr uint32_t kPpHeight = 4;
constexpr uint32_t kPpFormat = 8;
constexpr uint32_t kPpCount = 12;
constexpr uint32_t kPpAutoDepth = 0x20;
constexpr uint32_t kPpDepthFormat = 0x24;
constexpr uint32_t kPpFlags = 0x28;
constexpr uint32_t kPpInterval = 0x30;

struct PresentParams {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t count;
    uint32_t auto_depth;
    uint32_t depth_format;
    uint32_t interval;
};

PresentParams ReadPresentParams(uint32_t pp) {
    PresentParams p;
    p.width = R32(pp + kPpWidth);
    p.height = R32(pp + kPpHeight);
    p.format = R32(pp + kPpFormat);
    p.count = std::max<uint32_t>(R32(pp + kPpCount), 1);
    p.auto_depth = R32(pp + kPpAutoDepth);
    p.depth_format = R32(pp + kPpDepthFormat);
    p.interval = R32(pp + kPpInterval);
    if (!p.width) p.width = 640;
    if (!p.height) p.height = 480;
    LOGI("d3d: present parameters %ux%u format %02X, %u back buffers, swap effect %u, flags %X", p.width, p.height, p.format,
         p.count, R32(pp + 0x14), R32(pp + kPpFlags));
    return p;
}

void CreateBuffers(const PresentParams& p) {
    uint32_t color_fmt = gpu::LinearColorFormat(p.format);
    g_buffer_count = std::min<uint32_t>(p.count + 1, 3);
    for (uint32_t i = 0; i < g_buffer_count; i++) g_buffers[i] = NewSurface(p.width, p.height, color_fmt, 4);
    g_depth = 0;
    if (p.auto_depth) {
        uint32_t zf = gpu::LinearDepthFormat(p.depth_format);
        g_depth = NewSurface(p.width, p.height, zf, zf == 0x30 || zf == 0x31 ? 2 : 4);  // 0x30 LIN_D16, 0x31 LIN_F16
    }
}

void EnsureBackend(uint32_t w, uint32_t h) {
    if (g_backend) return;
    g_backend = gpu::CreateBackend();
    if (!g_backend->Init(w, h)) LOGE("d3d: renderer init failed");
    if (kRenderThread) g_backend = gpu::CreateThreadedBackend(std::move(g_backend));
}

// the device fields the recompiled getters read: targets, super sampling and depth scale
void ApplyDeviceTargets() {
    SetDev(kDevRenderTarget, g_buffers[1]);
    SetDev(kDevDepth, g_depth);
    SetDev(kDevBackBuffer, g_buffers[1]);
    SetDev(kDevFrontBuffer, g_buffers[1]);
    float one = 1.0f;
    uint32_t depth_format = g_depth ? R32(g_depth + kContainerFormat) >> 8 & 0xFF : 0;
    float zs = depth_format == 0x30 ? 65535.0f : 16777215.0f;
    std::memcpy(HostPtr(kDevice + kDevSuperX), &one, 4);
    std::memcpy(HostPtr(kDevice + kDevSuperY), &one, 4);
    std::memcpy(HostPtr(kDevice + kDevZScale), &zs, 4);
}

constexpr bool kVBlank = XDK_CDevice_VBlankCount != xdk::kUnknown && XDK_CDevice_VBlankEvent != xdk::kUnknown &&
                         XDK_CDevice_VBlankCallback != xdk::kUnknown;

// what the library's vertical blank interrupt leaves for the title: count, event, callback (the SDK's, which this
// file left out; Burnout 3's XMV player paces its films on the count)
void VerticalBlank(X86Context& ctx) {
    using clock = std::chrono::steady_clock;
    uint32_t info = mem::AllocSystem(12), shown = 0;
    auto next = clock::now();
    for (;;) {
        next = std::max(next + std::chrono::microseconds(16667), clock::now());
        std::this_thread::sleep_until(next);
        uint32_t count = Dev(XDK_CDevice_VBlankCount) + 1, swaps = Dev(kDevSwapCount);
        SetDev(XDK_CDevice_VBlankCount, count);
        ObjectRef event = FromPointer(kDevice + XDK_CDevice_VBlankEvent);
        SetEvent(*event);
        if (uint32_t callback = Dev(XDK_CDevice_VBlankCallback)) {
            // blank count, swaps shown, 1 when this blank showed one
            W32(info, count);
            W32(info + 4, swaps);
            W32(info + 8, swaps != shown);
            CallGuest(ctx, callback, {info});
        }
        shown = swaps;
        // the title clears the event in its own memory before a wait, which the host object does not see
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ResetEvent(*event);
    }
}
}  // namespace

HLE_STDCALL(Direct3D_CreateDevice, 6) {
    XDK_REQUIRE("d3d", XDK_DATA(D3D_Device), XDK_DATA(D3D_pDevice), XDK_DATA(D3D_DirtyFlags),
                XDK_DATA(D3D_DeferredTextureState), XDK_DATA(D3D_RenderState), XDK_DATA(D3D_Streams),
                XDK_DATA(D3D_SimpleRenderStateEncode));
    XDK_REQUIRE("d3d", XDK_KEY(CDevice_Push), XDK_KEY(CDevice_PushThreshold), XDK_KEY(CDevice_BaseVertex),
                XDK_KEY(CDevice_IndexBuffer), XDK_KEY(CDevice_ZScale), XDK_KEY(CDevice_SuperSampleX),
                XDK_KEY(CDevice_SuperSampleY), XDK_KEY(CDevice_Transforms), XDK_KEY(CDevice_Textures),
                XDK_KEY(CDevice_RenderTarget), XDK_KEY(CDevice_Depth), XDK_KEY(CDevice_BackBuffer),
                XDK_KEY(CDevice_FrontBuffer), XDK_KEY(CDevice_SwapCount), XDK_KEY(CDevice_Size),
                XDK_KEY(DirtyFlags_Texture), XDK_KEY(TextureState_Stage), XDK_KEY(Stream_Size),
                XDK_KEY(Stream_Stride), XDK_KEY(Stream_Buffer));
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t pp = a[4];  // D3DPRESENT_PARAMETERS
    PresentParams p = ReadPresentParams(pp);
    LOGI("d3d: CreateDevice %ux%u format %X buffers %u depth %u format %X interval %X flags %X", p.width, p.height,
         p.format, p.count, p.auto_depth, p.depth_format, p.interval, R32(pp + kPpFlags));
    std::memset(HostPtr(kDevice), 0, XDK_CDevice_Size);
    W32(kDevicePtr, kDevice);
    ScratchPush();

    CreateBuffers(p);
    EnsureBackend(p.width, p.height);
    g_state = gpu::State{};
    gpu::MarkAllState();
    g_state.viewport = {0, 0, p.width, p.height, 0.0f, 1.0f};
    ApplyDeviceTargets();
    // fields the library's init sets that inlined library code and the default states read (the SDK's)
    {
        float one = 1.0f;
        if (XDK_CDevice_AutoDepth != xdk::kUnknown) SetDev(XDK_CDevice_AutoDepth, g_depth);
        if (XDK_CDevice_BackBufferScale != xdk::kUnknown) {
            std::memcpy(HostPtr(kDevice + XDK_CDevice_BackBufferScale), &one, 4);
            std::memcpy(HostPtr(kDevice + XDK_CDevice_BackBufferScale + 4), &one, 4);
        }
        // 60 Hz, widescreen
        if (XDK_CDevice_DisplayFlags != xdk::kUnknown)
            SetDev(XDK_CDevice_DisplayFlags, 0x400000 | (app::Widescreen() ? 0x10000 : 0));
#if HAS_D3D_FvfShader
        // the current vertex shader: the library's FVF shader object, which inlined code reads through
        if (XDK_CDevice_VertexShader != xdk::kUnknown) SetDev(XDK_CDevice_VertexShader, SYM(D3D_FvfShader));
#endif
    }
    if (kVBlank) {
        // notification event, signalled
        SetDev(XDK_CDevice_VBlankEvent, 0x00040000);
        SetDev(XDK_CDevice_VBlankEvent + 4, 1);
        static bool started = false;
        if (!started) StartHostThread("vertical blank", VerticalBlank);
        started = true;
    }
    g_state.rt = SurfaceOf(g_buffers[1]);
    g_state.zs = SurfaceOf(g_depth);
    UpdateViewportConstants();
    ApplyDefaultStates(ctx);
    if (a[5]) W32(a[5], kDevice);
    return 0;
}

HLE_STDCALL(D3DDevice_Release, 0) { return 1; }

// synchronisation, the renderer never runs behind

namespace {
// perf diagnostic: who blocks on which surface, once each
void LogBlockOnce(X86Context& ctx, uint32_t data) {
    static std::unordered_set<uint32_t> seen;
    if (!diag::Perf() || !seen.insert(data).second) return;
    uint32_t code[4] = {};
    uint32_t n = 0;
    for (uint32_t i = 0; i < 32 && n < 4; i++) {
        uint32_t v = R32(ctx.esp + i * 4);
#ifdef __SWITCH__
        if (v >= X86CodeBase && v < X86CodeEnd) code[n++] = v;
#else
        if (dispatch::InCode(v)) code[n++] = v;
#endif
    }
    LOGI("d3d: BlockOnResource on surface %08X, stack %08X %08X %08X %08X", data, code[0], code[1], code[2], code[3]);
}
}  // namespace

HLE_STDCALL(D3D_BlockOnResource, 1) {
    uint32_t res = a[0];
    if (res && g_backend) {
        std::lock_guard<DeviceLock> lock(g_lock);
        uint32_t type = R32(res + kResCommon) & kTypeMask;
        if (type == kTypeTexture || type == kTypeSurface) {
            uint32_t data = mem::VirtualFromPhysical(R32(res + kResData));
            LogBlockOnce(ctx, data);
            g_backend->Sync(data, 0);
        } else {
            g_backend->WaitResource(res);
        }
    }
    gpu::MarkDirty(res);
    return 0;
}
// lock(resource, face, level, locked, rect, flags): D3DLOCK_NOOVERWRITE skips the block above, yet a
// title may read what the GPU drew. The pointer handed back is in the write combined view (0xF0000000 up), which on
// Horizon may be pages of its own (mem::WriteCombineAliased): it is moved to the contiguous view the renderer reads,
// the same memory on the console (Chaos Theory's films and loading screen are written through it).
HLE_ABI_(hle_abi_Lock2DSurface, hle_args_Lock2DSurface, "Lock2DSurface", ::hle::Map{},
         !hle_abi_Lock2DSurface::map.mapped || hle_abi_Lock2DSurface::map.n == 6)
X86_EXTERN_FUNC(GUEST_ORIG(Lock2DSurface));
X86_FUNC(GUEST(Lock2DSurface)) {
    const hle_args_Lock2DSurface a{ctx};
    uint32_t res = a[0], locked = a[3];
    if ((a[5] & 0x20) && res && g_backend) {  // D3DLOCK_NOOVERWRITE
        std::lock_guard<DeviceLock> lock(g_lock);
        g_backend->SyncLate(mem::VirtualFromPhysical(R32(res + kResData)));
    }
    GUEST_ORIG(Lock2DSurface)(ctx, base);
    if (!locked || mem::WriteCombineAliased()) return;
    uint32_t bits = R32(locked + 4);  // D3DLOCKED_RECT: Pitch, pBits
    if (bits >= mem::kWriteCombineBase && bits - mem::kWriteCombineBase < mem::kPhysicalSize)
        W32(locked + 4, mem::VirtualFromPhysical(bits - mem::kWriteCombineBase));
}
HLE_STDCALL(D3DResource_BlockUntilNotBusy, 1) {
    if (a[0] && g_backend) {
        std::lock_guard<DeviceLock> lock(g_lock);
        g_backend->WaitResource(a[0]);
    }
    gpu::MarkDirty(a[0]);
    return 0;
}
HLE_STDCALL(D3DResource_IsBusy, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t res = a[0];
    if (!res) return 0;
    // set on the device, a surface also through its texture
    uint32_t common = R32(res), parent = (common & 0x70000) == 0x50000 ? R32(res + 0x14) : 0;
    if ((common & 0x780000) || (parent && (R32(parent) & 0x780000))) return 1;
    return g_backend && g_backend->Busy(res) ? 1 : 0;
}
HLE_STDCALL(D3D_BlockOnTime, 2) { return 0; }
HLE_STDCALL(D3DDevice_BlockOnFence, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    if (g_backend) g_backend->WaitFence(a[0]);
    return 0;
}
HLE_STDCALL(D3DDevice_InsertFence, 0) {
    std::lock_guard<DeviceLock> lock(g_lock);
    return g_backend ? g_backend->Fence() : 0;
}
HLE_STDCALL(D3DDevice_IsFencePending, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    return g_backend && g_backend->FencePending(a[0]) ? 1 : 0;
}
HLE_STDCALL(D3D_SetFence, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    return g_backend ? g_backend->Fence() : 0;
}
HLE_STDCALL(D3D_KickOffAndWaitForIdle, 0) {
    std::lock_guard<DeviceLock> lock(g_lock);
    if (g_backend) g_backend->Flush();
    return 0;
}
HLE_FASTCALL(CDevice_KickOff, 0) { return 0; }

HLE_STDCALL(D3DDevice_MakeSpace, 0) {
    LOG_FIRST(16, "d3d: MakeSpace from %08X, some caller still pushes hardware commands", R32(ctx.esp));
    std::lock_guard<DeviceLock> lock(g_lock);
    return ScratchPush();
}
HLE_STDCALL(D3D_MakeRequestedSpace, 2) {
    LOG_FIRST(16, "d3d: MakeRequestedSpace from %08X", R32(ctx.esp));
    std::lock_guard<DeviceLock> lock(g_lock);
    return ScratchPush();
}

HLE_STDCALL(D3DDevice_BlockUntilVerticalBlank, 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
    return 0;
}
HLE_STDCALL(D3DDevice_SetFlickerFilter, 1) { return 0; }
HLE_STDCALL(D3DDevice_SetSoftDisplayFilter, 1) { return 0; }
HLE_STDCALL(D3DDevice_EnableOverlay, 1) { return 0; }
// the front buffer, read back at the guest size, is kept for the next instance after a quick reboot, which may
// fade from it at its first frames
HLE_STDCALL(D3DDevice_PersistDisplay, 0) {
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t front = g_buffers[0];
    uint32_t size = R32(front + kContainerSize);
    uint32_t pitch = ((size >> 24 & 0xFF) + 1) * 64;
    uint32_t height = (size >> 12 & 0xFFF) + 1;
    uint32_t bytes = pitch * height;
    uint32_t data = mem::VirtualFromPhysical(R32(front + kResData));
    if (g_backend) g_backend->Sync(data, bytes);
    uint32_t common = R32(front + kResCommon);
    kernel::SavePersistedDisplay(common, R32(front + kContainerFormat), size, HostPtr(data), bytes);
    LOGI("d3d: PersistDisplay, %u bytes", bytes);
    return 0;
}
HLE_STDCALL(D3DDevice_FlushVertexCache, 0) { return 0; }

namespace {
constexpr uint32_t kGammaRampBytes = 3 * 256;  // D3DGAMMARAMP: red, green, blue
}  // namespace

HLE_STDCALL(D3DDevice_SetGammaRamp, 2) {
    uint8_t ramp[kGammaRampBytes];
    std::memcpy(ramp, HostPtr(a[1]), kGammaRampBytes);
    std::lock_guard<DeviceLock> lock(g_lock);
    if (g_backend) g_backend->SetGamma(ramp);
    return 0;
}

// targets and presentation

HLE_STDCALL(D3DDevice_SetRenderTarget, 2) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t rt = a[0] ? a[0] : Dev(kDevRenderTarget);
    uint32_t zs = a[1];
    AddRef(ctx, rt);
    uint32_t old_rt = Dev(kDevRenderTarget);
    uint32_t old_zs = Dev(kDevDepth);
    SetDev(kDevRenderTarget, rt);
    SetDev(kDevDepth, zs);
    AddRef(ctx, zs);
    Release(ctx, old_rt);
    Release(ctx, old_zs);
    g_state.rt = SurfaceOf(rt);
    g_state.zs = SurfaceOf(zs);
    // SetRenderTarget resets the viewport to the whole target, which ends any scissor rectangles as SetViewport does
    uint32_t w;
    uint32_t h;
    gpu::SurfaceSize(g_state.rt, w, h);
    g_state.viewport = {0, 0, w, h, 0.0f, 1.0f};
    g_state.scissor_count = 0;
    Mark(g_state.scissor_count);
    gpu::MarkConstants(g_state, &g_state.viewport, sizeof(g_state.viewport));
    UpdateViewportConstants();
    // the depth scale of the new depth buffer, as the library's SetRenderTarget stores it for inlined readers
    std::memcpy(HostPtr(kDevice + kDevZScale), &g_state.zscale, 4);
    return 0;
}

HLE_STDCALL(D3DDevice_GetBackBuffer2, 1) {
    int32_t i = int32_t(a[0]);
    // -1 the front buffer, 0 and up the back buffers
    uint32_t back = std::min<uint32_t>(uint32_t(i) + 1, g_buffer_count - 1);
    uint32_t s = i < 0 ? g_buffers[0] : g_buffers[back];
    W32(s, R32(s) + 1);
    return s;
}

HLE_STDCALL(D3DDevice_GetRenderTarget2, 0) {
    uint32_t s = Dev(kDevRenderTarget);
    if (s) W32(s, R32(s) + 1);
    return s;
}

HLE_STDCALL(D3DDevice_GetDepthStencilSurface2, 0) {
    uint32_t s = Dev(kDevDepth);
    if (s) W32(s, R32(s) + 1);
    return s;
}

namespace {
std::atomic<uint32_t> g_presents{0};
uint64_t g_backend_presents = 0;

constexpr bool kGammaKnown = XDK_CDevice_GammaPending != xdk::kUnknown && XDK_CDevice_GammaRamps != xdk::kUnknown;

// the ramp an inlined SetGammaRamp left for the vertical blank that shows this swap
void ApplyPendingGamma() {
    if (!g_backend || !kGammaKnown) return;
    uint32_t i = Dev(kDevSwapCount) & 1;
    uint32_t pending = XDK_CDevice_GammaPending + i * 4;
    if (Dev(pending) != 1) return;
    SetDev(pending, 0);
    const void* ramp = HostPtr(kDevice + XDK_CDevice_GammaRamps + i * kGammaRampBytes);
    g_backend->SetGamma(static_cast<const uint8_t*>(ramp));
}

// like the XDK, the surfaces stay put and their memory rotates: titles keep back buffer pointers and copy its data
void RotateBuffers() {
    uint32_t last = g_buffers[g_buffer_count - 1];
    uint32_t data = R32(last + kResData);
    uint32_t lock = R32(last + kResLock);
    for (uint32_t i = g_buffer_count - 1; i > 0; i--) {
        W32(g_buffers[i] + kResData, R32(g_buffers[i - 1] + kResData));
        W32(g_buffers[i] + kResLock, R32(g_buffers[i - 1] + kResLock));
    }
    W32(g_buffers[0] + kResData, data);
    W32(g_buffers[0] + kResLock, lock);
}
}  // namespace

namespace {
// a frame's GPU wait a thread put off: 1 + the frame
thread_local uint64_t t_gpu_wait = 0;

void PutOffWait() {
    if (uint64_t n = std::exchange(t_gpu_wait, 0)) gpu::WaitGpuFrame(n - 1);
}
// presented inside a critical section (the loading screen's film loop, in the engine's), the wait is paid as the
// thread leaves its last one: the loader waiting on it runs while the GPU draws
const bool g_put_off = (kernel::OnCriticalSectionsReleased(PutOffWait), true);
}  // namespace

HLE_STDCALL(D3DDevice_Swap, 1) {
    PutOffWait();  // presenting again without having left the section
    game::WaitWhileUnfocused();
    app::SplashFirstFrame();
    // handed over from the previous instance: the window opens on the second frame, the first picture with
    // anything drawn over it right after
    if (app::HandingOver() && g_presents >= 2) {
        {
            std::lock_guard<DeviceLock> lock(g_lock);
            if (g_backend) g_backend->Flush();
        }
        app::FinishHandover();
    }
    std::lock_guard<DeviceLock> lock(g_lock);
    g_presents++;
    // the kept display is shown until the title presents its own
    kernel::SetSavedDataAddress(0);
    ApplyPendingGamma();
    Walk(Dev(kDevPush));  // reports asked for at the end of the frame
    if (g_backend) {
        g_backend->Present(SurfaceOf(g_buffers[1]));
        // the title records one frame while the GPU draws the one before it: a GPU bound frame rate then paces the
        // game like a frame rate cap, and the frame times the game measures match the frames shown
        if (g_backend_presents) {
            if (kernel::CriticalSectionsHeld()) t_gpu_wait = g_backend_presents;
            else gpu::WaitGpuFrame(g_backend_presents - 1);
        }
        g_backend_presents++;
    }
    g_fog = {};
    app::PaceFrame();
    RotateBuffers();
    g_state.rt = SurfaceOf(Dev(kDevRenderTarget));
    uint32_t n = Dev(kDevSwapCount) + 1;
    SetDev(kDevSwapCount, n);
    return n;
}

HLE_STDCALL(D3DDevice_Clear, 6) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    const uint8_t* rects = a[0] && a[1] ? static_cast<const uint8_t*>(HostPtr(a[1])) : nullptr;
    if (g_backend) g_backend->Clear(g_state, a[0], rects, a[2], a[3], ArgF(a, 4), a[5]);
    return 0;
}

HLE_STDCALL(D3DDevice_CopyRects, 5) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    if (g_backend) g_backend->Copy(SurfaceOf(a[0]), SurfaceOf(a[3]), a[2], a[1], a[4], 1.0f, 1.0f);
    return 0;
}

HLE_STDCALL(D3DDevice_SetViewport, 1) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t v = a[0];
    g_state.viewport = {R32(v), R32(v + 4), R32(v + 8), R32(v + 12), GF(v + 16), GF(v + 20)};
    gpu::MarkConstants(g_state, &g_state.viewport, sizeof(g_state.viewport));
    g_state.scissor_count = 0;
    Mark(g_state.scissor_count);
    UpdateViewportConstants();
    return 0;
}

HLE_STDCALL(D3DDevice_SetScissors, 3) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    g_state.scissor_count = std::min<uint32_t>(a[0], 8);
    for (uint32_t i = 0; i < g_state.scissor_count * 4; i++) g_state.scissors[i] = R32(a[2] + i * 4);
    Mark(g_state.scissor_count);
    Mark(g_state.scissors);
    return 0;
}

HLE_STDCALL(D3DDevice_SetScreenSpaceOffset, 2) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    g_state.ss_offset_x = ArgF(a, 0);
    g_state.ss_offset_y = ArgF(a, 1);
    Mark(g_state.ss_offset_x);
    Mark(g_state.ss_offset_y);
    // The game also reads these fields directly when building projection constants.
    std::memcpy(HostPtr(kDevice + XDK_CDevice_ScreenSpaceOffset), &g_state.ss_offset_x, sizeof(float));
    std::memcpy(HostPtr(kDevice + XDK_CDevice_ScreenSpaceOffset + 4), &g_state.ss_offset_y, sizeof(float));
    UpdateViewportConstants();
    return 0;
}

// render states

HLE_FASTCALL(D3DDevice_SetRenderState_Simple, 0) {
    FlushImmediate();
    uint32_t method = a[0] & 0x1FFC;
    uint32_t value = a[1];
    g_state.simple[method >> 2] = value;
    Mark(g_state.simple[method >> 2]);
    return 0;
}

HLE_STDCALL(D3DDevice_SetRenderStateNotInline, 2) {
    FlushImmediate();
    uint32_t rs = a[0];
    uint32_t v = a[1];
    if (rs < gpu::kRsDeferredFirst) {
        uint32_t method = R32(kSimpleEncode + rs * 4) & 0x1FFC;
        g_state.simple[method >> 2] = v;
        Mark(g_state.simple[method >> 2]);
        W32(kRenderState + rs * 4, v);  // titles read their states back from the library's table
    } else if (rs < gpu::kRsMax) {
        SetComplex(rs, v);
    }
    return 0;
}

#define COMPLEX_STATE(name, rs)                       \
    HLE_STDCALL(D3DDevice_SetRenderState_##name, 1) { \
        SetComplex(rs, a[0]);                         \
        return 0;                                     \
    }
COMPLEX_STATE(PSTextureModes, gpu::kRsPsTextureModes)
COMPLEX_STATE(VertexBlend, gpu::kRsVertexBlend)
COMPLEX_STATE(FogColor, gpu::kRsFogColor)
COMPLEX_STATE(FillMode, gpu::kRsFillMode)
COMPLEX_STATE(BackFillMode, gpu::kRsBackFillMode)
COMPLEX_STATE(TwoSidedLighting, gpu::kRsTwoSidedLighting)
COMPLEX_STATE(NormalizeNormals, gpu::kRsNormalizeNormals)
COMPLEX_STATE(ZEnable, gpu::kRsZEnable)
COMPLEX_STATE(StencilEnable, gpu::kRsStencilEnable)
COMPLEX_STATE(StencilFail, gpu::kRsStencilFail)
COMPLEX_STATE(FrontFace, gpu::kRsFrontFace)
COMPLEX_STATE(CullMode, gpu::kRsCullMode)
COMPLEX_STATE(TextureFactor, gpu::kRsTextureFactor)
COMPLEX_STATE(LogicOp, gpu::kRsLogicOp)
COMPLEX_STATE(EdgeAntiAlias, gpu::kRsEdgeAntiAlias)
COMPLEX_STATE(MultiSampleAntiAlias, gpu::kRsMultiSampleAntiAlias)
COMPLEX_STATE(MultiSampleMask, gpu::kRsMultiSampleMask)
COMPLEX_STATE(MultiSampleMode, gpu::kRsMultiSampleMode)
COMPLEX_STATE(MultiSampleRenderTargetMode, gpu::kRsMultiSampleRenderTargetMode)
COMPLEX_STATE(ShadowFunc, gpu::kRsShadowFunc)
COMPLEX_STATE(LineWidth, gpu::kRsLineWidth)
COMPLEX_STATE(SampleAlpha, gpu::kRsSampleAlpha)
COMPLEX_STATE(Dxt1NoiseEnable, gpu::kRsDxt1NoiseEnable)
COMPLEX_STATE(YuvEnable, gpu::kRsYuvEnable)
COMPLEX_STATE(OcclusionCullEnable, gpu::kRsOcclusionCullEnable)
COMPLEX_STATE(StencilCullEnable, gpu::kRsStencilCullEnable)
COMPLEX_STATE(RopZCmpAlwaysRead, gpu::kRsRopZCmpAlwaysRead)
COMPLEX_STATE(RopZRead, gpu::kRsRopZRead)
COMPLEX_STATE(DoNotCullUncompressed, gpu::kRsDoNotCullUncompressed)

HLE_STDCALL(D3DDevice_SetTextureState_TexCoordIndex, 2) {
    FlushImmediate();
    g_state.tss[a[0] & 3][gpu::kTssTexCoordIndex] = a[1];
    Mark(g_state.tss[a[0] & 3]);
    W32(kTextureState + ((a[0] & 3) * kStageStates + gpu::kTssTexCoordIndex) * 4, a[1]);
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureState_BumpEnv, 3) {
    FlushImmediate();
    if (a[1] >= gpu::kTssBumpEnvMat00 && a[1] <= gpu::kTssBumpEnvLOffset) g_state.tss[a[0] & 3][a[1]] = a[2];
    Mark(g_state.tss[a[0] & 3]);
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureState_BorderColor, 2) {
    FlushImmediate();
    g_state.tss[a[0] & 3][gpu::kTssBorderColor] = a[1];
    Mark(g_state.tss[a[0] & 3]);
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureState_ColorKeyColor, 2) {
    FlushImmediate();
    g_state.tss[a[0] & 3][gpu::kTssColorKeyColor] = a[1];
    Mark(g_state.tss[a[0] & 3]);
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureStageStateNotInline, 3) {
    FlushImmediate();
    uint32_t stage = a[0] & 3;
    uint32_t type = a[1];
    uint32_t v = a[2];
    if (type < gpu::kTssCount) {
        g_state.tss[stage][type] = v;
        Mark(g_state.tss[stage]);
        W32(kTextureState + (stage * kStageStates + type) * 4, v);
    }
    return 0;
}

namespace {
// the XDK's transform types: view 0, projection 1, texture 2 to 5, world 6 to 9; the renderer keeps Direct3D 8's
// numbers (view 2, projection 3, texture 16, world 256)
uint32_t D3D8TransformType(uint32_t t) {
    if (t < 2) return t + 2;
    if (t < 6) return t + 14;
    return t + 250;
}
}  // namespace

// the device copy is what GetTransform reads
HLE_STDCALL(D3DDevice_SetTransform, 2) {
    FlushImmediate();
    uint32_t t = a[0];
    if (t >= 10) return 0;
    std::memcpy(HostPtr(kDevice + kDevTransforms + t * 64), HostPtr(a[1]), 64);
    uint32_t pc = D3D8TransformType(t);
    std::memcpy(g_state.transforms[pc].data(), HostPtr(a[1]), 64);
    Mark(g_state.transforms[pc]);
    return 0;
}

HLE_STDCALL(D3DDevice_SetMaterial, 1) {
    FlushImmediate();
    std::memcpy(g_state.material.data(), HostPtr(a[0]), 17 * 4);
    Mark(g_state.material);
    return 0;
}

// the XDK keeps its own light lists, the renderer gets a copy
HLE_WRAP(D3DDevice_SetLight, 2) {
    FlushImmediate();
    uint32_t i = a[0];
    uint32_t l = a[1];
    if (i < 8 && l) {
        std::lock_guard<DeviceLock> lock(g_lock);
        std::memcpy(g_state.lights[i].data(), HostPtr(l), 26 * 4);
        Mark(g_state.lights[i]);
    }
}
HLE_WRAP(D3DDevice_LightEnable, 2) {
    FlushImmediate();
    uint32_t i = a[0];
    uint32_t on = a[1];
    if (i < 8) {
        std::lock_guard<DeviceLock> lock(g_lock);
        g_state.light_enable = on ? g_state.light_enable | 1u << i : g_state.light_enable & ~(1u << i);
        Mark(g_state.light_enable);
    }
}

// resources in use

HLE_STDCALL(D3DDevice_SetTexture, 2) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t stage = a[0] & 3;
    uint32_t tex = a[1];
    uint32_t old = Dev(kDevTextures + stage * 4);
    // bound again: the AddRef and Release would cancel out
    bool same = tex == old;
    if (!same) AddRef(ctx, tex);
    SetDev(kDevTextures + stage * 4, tex);
    if (!same) Release(ctx, old);
    g_state.textures[stage] = tex;
    W32(kDirtyFlags, R32(kDirtyFlags) | XDK_DirtyFlags_Texture);
    return 0;
}

// SetPalette(stage, palette): the colours a P8 texture of the stage looks up
HLE_STDCALL(D3DDevice_SetPalette, 2) {
    FlushImmediate();
    XDK_REQUIRE("d3d", XDK_KEY(CDevice_Palettes));
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t stage = a[0] & 3;
    uint32_t pal = a[1];
    uint32_t old = Dev(kDevPalettes + stage * 4);
    AddRef(ctx, pal);
    SetDev(kDevPalettes + stage * 4, pal);
    Release(ctx, old);
    g_state.palettes[stage] = pal;
    return 0;
}

// SwitchTexture(method, data, format), fastcall: a swizzled texture of the bound one's shape replaces it. It is
// bound through a header of the stage's own holding the bound texture's fields with the new data and format.
HLE_FASTCALL(D3DDevice_SwitchTexture, 1) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    static uint32_t headers[4];
    // texture methods from 0x1B00, 0x40 per stage
    uint32_t stage = (((a[0] & 0x1FFC) - 0x1B00) >> 6) & 3;
    uint32_t cur = g_state.textures[stage];
    uint32_t& h = headers[stage];
    if (!h) h = mem::AllocSystem(kHeaderBytes);
    if (cur && cur != h) std::memcpy(HostPtr(h), HostPtr(cur), kHeaderBytes);
    W32(h + kResData, a[1]);
    W32(h + kContainerFormat, a[2]);
    g_state.textures[stage] = h;
    return 0;
}

HLE_STDCALL(D3DDevice_SetStreamSource, 3) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t n = a[0] & 15;
    uint32_t vb = a[1];
    uint32_t stride = a[2];
    uint32_t stream = kStreams + n * kStreamSize;
    uint32_t old = R32(stream + XDK_Stream_Buffer);
    bool same = vb == old;
    if (!same) AddRef(ctx, vb);
    W32(stream + XDK_Stream_Stride, stride);
    W32(stream + XDK_Stream_Buffer, vb);
    if (!same) Release(ctx, old);
    g_state.streams[n] = {vb, stride};
    return 0;
}

HLE_STDCALL(D3DDevice_SetIndices, 2) {
    FlushImmediate();
    XDK_REQUIRE("d3d", XDK_DATA(D3D_IndexData));
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t ib = a[0];
    uint32_t old = Dev(kDevIndexBuffer);
    bool same = ib == old;
    if (!same) AddRef(ctx, ib);
    W32(kIndexData, ib ? R32(ib + kResData) : 0);
    SetDev(kDevIndexBuffer, ib);
    SetDev(kDevBaseVertex, a[1]);
    if (!same) Release(ctx, old);
    g_state.index_buffer = ib;
    g_state.index_data = ib ? R32(ib + kResData) : 0;
    g_state.base_vertex = a[1];
    Mark(g_state.index_buffer);
    Mark(g_state.index_data);
    Mark(g_state.base_vertex);
    return 0;
}

// shaders

HLE_STDCALL(D3DDevice_CreateVertexShader, 4) {
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t decl = a[0];
    uint32_t func = a[1];
    uint32_t out = a[2];
    auto vs = std::make_shared<gpu::VertexShader>();
    if (decl) {
        for (uint32_t i = 0; i < 1024; i++) {
            uint32_t t = R32(decl + i * 4);
            vs->decl.push_back(t);
            if (t == 0xFFFFFFFF) break;
        }
    }
    if (func) {
        uint32_t hdr = R32(func);
        vs->program_type = hdr & 0xFFFF;
        uint32_t n = hdr >> 16;
        for (uint32_t i = 0; i < n * 4; i++) vs->program.push_back(R32(func + 4 + i * 4));
    }
    gpu::ParseDeclaration(*vs);
    uint32_t rec = mem::AllocSystem(16, 16);
    vs->handle = rec | 1;
    g_vs.map[vs->handle] = vs;
    W32(out, vs->handle);
    LOG_FIRST(64, "d3d: vertex shader %08X, %zu decl tokens, %zu instructions, type %X", vs->handle, vs->decl.size(),
              vs->program.size() / 4, vs->program_type);
    return 0;
}

HLE_STDCALL(D3DDevice_DeleteVertexShader, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    auto it = g_vs.map.find(a[0]);
    if (it != g_vs.map.end()) {
        mem::FreeSystem(a[0] & ~1u);
        g_vs.map.erase(it);
        g_vs.recent.fill({});
    }
    return 0;
}

HLE_STDCALL(D3DDevice_SetVertexShader, 1) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t h = a[0];
    g_state.vs_handle = h;
    Mark(g_state.vs_handle);
    const std::shared_ptr<gpu::VertexShader>* vs = h & 1 ? g_vs.Find(h) : nullptr;
    Bind(g_state.vs, vs);
    if (h & 1) {
        if (vs) {
            // constants declared with the shader load when it is selected
            for (auto& [reg, v] : (*vs)->constants) {
                if (reg < kVsConstants) {
                    g_state.vsc[reg] = v;
                    gpu::MarkConstants(g_state, &g_state.vsc[reg], sizeof(v));
                }
            }
        } else {
            LOG_FIRST(8, "d3d: SetVertexShader with unknown handle %08X", h);
        }
    }
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstant1Fast, 0) {
    FlushImmediate();
    uint32_t reg = a[0];
    if (reg < kVsConstants) {
        std::memcpy(g_state.vsc[reg].data(), HostPtr(a[1]), 16);
        gpu::MarkConstants(g_state, &g_state.vsc[reg], 16);
    }
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstant1, 0) {
    FlushImmediate();
    uint32_t reg = a[0];
    if (reg < kVsConstants) {
        std::memcpy(g_state.vsc[reg].data(), HostPtr(a[1]), 16);
        gpu::MarkConstants(g_state, &g_state.vsc[reg], 16);
    }
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstant4, 0) {
    FlushImmediate();
    uint32_t reg = a[0];
    uint32_t src = a[1];
    if (reg < kVsConstants) {
        std::memcpy(g_state.vsc[reg].data(), HostPtr(src), std::min(4u, kVsConstants - reg) * 16);
        gpu::MarkConstants(g_state, &g_state.vsc[reg], std::min(4u, kVsConstants - reg) * 16);
    }
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstantNotInlineFast, 1) {
    FlushImmediate();
    uint32_t reg = a[0];
    uint32_t src = a[1];
    uint32_t dwords = a[2];
    if (reg < kVsConstants) {
        std::memcpy(g_state.vsc[reg].data(), HostPtr(src), std::min(dwords / 4, kVsConstants - reg) * 16);
        gpu::MarkConstants(g_state, &g_state.vsc[reg], std::min(dwords / 4, kVsConstants - reg) * 16);
    }
    return 0;
}

HLE_STDCALL(D3DDevice_LoadVertexShader, 2) {
    FlushImmediate();
    LOG_FIRST(4, "d3d: LoadVertexShader %08X at %u is not supported", a[0], a[1]);
    return 0;
}
HLE_STDCALL(D3DDevice_SelectVertexShader, 2) {
    FlushImmediate();
    LOG_FIRST(4, "d3d: SelectVertexShader %08X at %u is not supported", a[0], a[1]);
    return 0;
}
HLE_STDCALL(D3DDevice_SetShaderConstantMode, 1) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    g_own_constants = a[0] & 0x10;
    UpdateViewportConstants();
    return 0;
}

HLE_STDCALL(D3DDevice_CreatePixelShader, 2) {
    std::lock_guard<DeviceLock> lock(g_lock);
    auto ps = std::make_shared<gpu::PixelShader>();
    std::memcpy(ps->def, HostPtr(a[0]), sizeof(ps->def));
    uint32_t rec = mem::AllocSystem(16, 16);
    ps->handle = rec;
    g_ps.map[rec] = ps;
    W32(a[1], rec);
    return 0;
}

HLE_STDCALL(D3DDevice_DeletePixelShader, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    if (g_ps.map.erase(a[0])) {
        mem::FreeSystem(a[0]);
        g_ps.recent.fill({});
    }
    return 0;
}

HLE_STDCALL(D3DDevice_SetPixelShader, 1) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    if (!a[0]) {
        Bind<gpu::PixelShader>(g_state.ps, nullptr);
        return 0;
    }
    if (const std::shared_ptr<gpu::PixelShader>* found = g_ps.Find(a[0])) {
        Bind(g_state.ps, found);
    } else if (XDK_PixelShader_Definition != xdk::kUnknown) {
        // made by library code the title inlined: the object points at its definition, handles are reused
        static std::unordered_map<uint32_t, std::shared_ptr<gpu::PixelShader>> made;
        const void* def = HostPtr(R32(a[0] + XDK_PixelShader_Definition));
        auto& ps = made[a[0]];
        if (!ps || !SameBytes(ps->def, def, sizeof(ps->def))) {
            ps = std::make_shared<gpu::PixelShader>();
            ps->handle = a[0];
            std::memcpy(ps->def, def, sizeof(ps->def));
        }
        Bind(g_state.ps, &ps);
    } else {
        Bind<gpu::PixelShader>(g_state.ps, nullptr);
        LOG_FIRST(8, "d3d: SetPixelShader with unknown handle %08X", a[0]);
        return 0;
    }
    // Reload every method, including constants overwritten since the previous
    // bind. Adjacent runs in D3DPIXELSHADERDEF map to adjacent method words.
    const uint32_t* d = g_state.ps->def;
    static_assert(offsetof(gpu::State, simple) == 0);
    // Derive the dirty masks from the same runs, including partial pieces.
    // The constant offsets let the compiler fold all seven masks.
    uint64_t pieces[2]{};
    static_assert(sizeof(g_state.simple) == sizeof(pieces) * 8 * gpu::kStatePiece);
    auto load = [&](uint32_t method, unsigned first, unsigned count) {
        std::memcpy(&g_state.simple[method >> 2], d + first, count * sizeof(*d));
        for (size_t piece = method / gpu::kStatePiece;
             piece <= (method + count * sizeof(*d) - 1) / gpu::kStatePiece; ++piece)
            pieces[piece / 64] |= 1ull << (piece % 64);
    };
    static_assert(gpu::kMPsFinalEfgh == gpu::kMPsFinalAbcd + 4);
    static_assert(gpu::kMPsConstant1 == gpu::kMPsConstant0 + 32 &&
                  gpu::kMPsAlphaOutputs == gpu::kMPsConstant0 + 64 &&
                  gpu::kMPsRgbInputs == gpu::kMPsConstant0 + 96);
    static_assert(gpu::kMPsFinalConstant1 == gpu::kMPsFinalConstant0 + 4);
    static_assert(gpu::kMPsCombinerCount == gpu::kMPsRgbOutputs + 32);
    static_assert(gpu::kMPsInputTexture == gpu::kMPsDotMapping + 4);
    load(gpu::kMPsAlphaInputs, 0, 8);
    load(gpu::kMPsFinalAbcd, 8, 2);
    load(gpu::kMPsConstant0, 10, 32);
    load(gpu::kMPsCompareMode, 42, 1);
    load(gpu::kMPsFinalConstant0, 43, 2);
    load(gpu::kMPsRgbOutputs, 45, 9);
    load(gpu::kMPsDotMapping, 55, 2);
    for (size_t i = 0; i < 2; ++i) gpu::SetBits(gpu::g_state_dirty[i], pieces[i]);
    SetComplex(gpu::kRsPsTextureModes, d[54]);
    return 0;
}

HLE_STDCALL(D3DDevice_SetPixelShaderConstant, 3) {
    FlushImmediate();
    std::lock_guard<DeviceLock> lock(g_lock);
    uint32_t reg = a[0];
    uint32_t src = a[1];
    uint32_t n = a[2];
    uint32_t i = 0;
    for (; i < n && reg + i < kPsConstants; i++) std::memcpy(g_state.psc[reg + i].data(), HostPtr(src + i * 16), 16);
    if (i) gpu::MarkConstants(g_state, &g_state.psc[reg], i * 16);  // one atomic for the registers written
    gpu::ApplyPixelConstants(g_state, reg, n);
    Mark(g_state.simple[gpu::kMPsFinalConstant0 >> 2]);
    Mark(g_state.simple[gpu::kMPsFinalConstant1 >> 2]);
    gpu::MarkState(g_state, &g_state.simple[gpu::kMPsConstant0 >> 2], 8 * 4);
    gpu::MarkState(g_state, &g_state.simple[gpu::kMPsConstant1 >> 2], 8 * 4);
    return 0;
}

// drawing

HLE_STDCALL(D3DDevice_DrawVertices, 3) {
    std::lock_guard<DeviceLock> lock(g_lock);
    Walk(Dev(kDevPush));  // a visibility test begun since the last draw counts this one
    SyncDeferred();
    LatchFog();
    if (g_backend) g_backend->Draw(g_state, a[0], a[1], a[2], nullptr);
    return 0;
}

HLE_STDCALL(D3DDevice_DrawIndexedVertices, 3) {
    std::lock_guard<DeviceLock> lock(g_lock);
    Walk(Dev(kDevPush));
    SyncDeferred();
    LatchFog();
    const uint8_t* indices = a[2] ? static_cast<const uint8_t*>(HostPtr(a[2])) : nullptr;
    if (g_backend) g_backend->Draw(g_state, a[0], 0, a[1], indices);
    return 0;
}

// DrawVerticesUP(prim, count, vertices, stride): the vertices are copied to a ring the render thread reads, stream 0
// points there through a vertex buffer header for the draw. A half of the ring is written again once the draws
// that read it are done.
namespace {
constexpr uint32_t kUpRing = 4u << 20;
constexpr uint32_t kUpHalf = kUpRing / 2;
uint32_t g_up_ring = 0;
uint32_t g_up_pos = 0;
uint32_t g_up_header = 0;
uint32_t g_up_fence[2] = {};

uint32_t UpVertices(const void* src, uint32_t bytes) {
    if (!g_up_ring) {
        g_up_ring = mem::AllocContiguous(kUpRing, 0, 0xFFFFFFFF, 0x1000);
        g_up_header = mem::AllocSystem(kHeaderBytes);
        std::memset(HostPtr(g_up_header), 0, kHeaderBytes);
        W32(g_up_header + kResCommon, 1);  // a vertex buffer, one reference
    }
    bytes = std::min(bytes, kUpHalf);
    uint32_t room = (bytes + 63) & ~63u;
    uint32_t pos = g_up_pos + room > kUpRing ? 0 : g_up_pos;
    // the halves the last copy ended in and this one ends in
    uint32_t from = g_up_pos ? (g_up_pos - 1) / kUpHalf : 1;
    uint32_t to = (pos + room - 1) / kUpHalf;
    if (to != from) {
        g_up_fence[from] = g_backend->Fence();
        g_backend->WaitFence(g_up_fence[to]);
    }
    std::memcpy(HostPtr(g_up_ring + pos), src, bytes);
    g_up_pos = pos + room;
    W32(g_up_header + kResData, mem::PhysicalFromVirtual(g_up_ring + pos));
    return g_up_header;
}

void DrawUp(uint32_t prim, uint32_t count, const void* vertices, uint32_t stride) {
    if (!g_backend || !count || !stride) return;
    SyncDeferred();
    LatchFog();
    auto stream = g_state.streams[0];
    g_state.streams[0] = {UpVertices(vertices, count * stride), stride};
    g_backend->Draw(g_state, prim, 0, count, nullptr);
    g_state.streams[0] = stream;
}

// bytes per vertex of the bound format: stream 0 of the FVF or of the shader's declaration
uint32_t VertexBytes() {
    if (g_state.vs_handle & 1) return g_state.vs ? g_state.vs->stream_stride[0] : 0;
    gpu::VertexShader fvf;
    gpu::FvfInputs(g_state.vs_handle, fvf);
    return fvf.stream_stride[0];
}

uint32_t g_push_begin = 0;
}  // namespace

// Begin/End immediate mode. Titles inline Begin and the vertex data calls, so their commands are read from the
// scratch buffer.
namespace d3d {
namespace {
// push buffer methods: begin/end, inline vertices, vertex data of 2 floats, 4 bytes and 4 floats per slot
constexpr uint32_t kMBeginEnd = 0x17FC;
constexpr uint32_t kMInlineArray = 0x1818;
constexpr uint32_t kMVertexData2F = 0x1880;
constexpr uint32_t kMVertexData2FEnd = 0x1900;
constexpr uint32_t kMVertexData4UB = 0x1940;
constexpr uint32_t kMVertexData4UBEnd = 0x1980;
constexpr uint32_t kMVertexData4F = 0x1A00;
constexpr uint32_t kMVertexData4FEnd = 0x1B00;

constexpr uint32_t kImSlots = 16;
constexpr uint32_t kImFloats = kImSlots * 4;

uint32_t g_im_prim = 0;           // open primitive
uint32_t g_im_mask = 0;           // slots it wrote
float g_im_attr[kImFloats];       // 16 slots of x y z w
std::vector<float> g_im_vertices;  // every slot per vertex

// visibility tests: depth passing pixels are counted while enabled, a report gets the count since the clear,
// at a physical address in the first 16 MB
void ApplyVisibilityMethod(uint32_t m, uint32_t v) {
    constexpr uint32_t kReportAddressMask = 0xFFFFFF;
    if (m == gpu::kMCountEnable) {
        g_state.simple[gpu::kMCountEnable >> 2] = v;
        Mark(g_state.simple[gpu::kMCountEnable >> 2]);
    }
    if (!g_backend) return;
    if (m == gpu::kMClearReport) g_backend->ClearReport();
    if (m == gpu::kMGetReport) g_backend->GetReport(mem::VirtualFromPhysical(v & kReportAddressMask));
}

// draws the open primitive: the slots it wrote are FLOAT4 inputs of the bound program, or of the fixed pipeline
void EndPrimitive() {
    struct Made {
        std::shared_ptr<gpu::VertexShader> from;
        std::shared_ptr<gpu::VertexShader> vs;
    };
    // the render thread tells shaders apart by pointer: one object per program and slot set, the program kept alive
    static std::map<std::pair<gpu::VertexShader*, uint32_t>, Made> made;
    static std::vector<float> packed;
    uint32_t prim = g_im_prim;
    uint32_t count = uint32_t(g_im_vertices.size() / kImFloats);
    uint32_t handle = g_state.vs_handle;
    g_im_prim = 0;
    if (!prim || !count) return;
    // D3DFVF_XYZRHW: screen space vertices for the fixed pipeline, drawn with the FVF handle so they stay untransformed
    const bool pretransformed = !(handle & 1) && (handle & 0xE) == 4;
    auto bound = g_state.vs;
    auto from = handle & 1 ? bound : nullptr;
    Made& m = made[{from.get(), g_im_mask}];
    if (!m.vs) {
        m.from = from;
        m.vs = std::make_shared<gpu::VertexShader>();
        if (from) {
            m.vs->program = from->program;
            m.vs->program_type = from->program_type;
        }
        for (uint32_t s = 0; s < kImSlots; s++) {
            if (!(g_im_mask >> s & 1)) continue;
            m.vs->inputs[s] = {0, m.vs->stream_stride[0], 0x42};  // FLOAT4
            m.vs->stream_stride[0] += 16;
        }
    }
    packed.clear();
    for (uint32_t v = 0; v < count; v++) {
        for (uint32_t s = 0; s < kImSlots; s++) {
            const float* slot = &g_im_vertices[v * kImFloats + s * 4];
            if (g_im_mask >> s & 1) packed.insert(packed.end(), slot, slot + 4);
        }
    }
    g_state.vs = m.vs;
    g_state.vs_handle = pretransformed ? handle : handle | 1;
    Mark(g_state.vs_handle);
    DrawUp(prim, count, packed.data(), m.vs->stream_stride[0]);
    g_state.vs = bound;
    g_state.vs_handle = handle;
    Mark(g_state.vs_handle);
}

// one value of a method: begin/end opens or draws the primitive, vertex data fills a slot
void ApplyImmediateMethod(uint32_t m, uint32_t v) {
    float f;
    float* a = g_im_attr;
    bool last = true;  // the slot's last component
    std::memcpy(&f, &v, 4);
    if (m == kMBeginEnd) {  // 0 ends
        if (v) {
            g_im_prim = v;
            g_im_mask = 0;
            g_im_vertices.clear();
        } else {
            EndPrimitive();
        }
        return;
    }
    if (m >= kMVertexData2F && m < kMVertexData2FEnd) {  // 2 floats, z = 0 and w = 1
        a += (m - kMVertexData2F) / 8 * 4;
        last = (m - kMVertexData2F) / 4 & 1;
        a[last] = f;
        a[2] = 0;
        a[3] = 1;
    } else if (m >= kMVertexData4UB && m < kMVertexData4UBEnd) {  // 4 bytes
        a += (m - kMVertexData4UB) / 4 * 4;
        for (int c = 0; c < 4; c++) a[c] = (v >> c * 8 & 0xFF) / 255.0f;
    } else if (m >= kMVertexData4F && m < kMVertexData4FEnd) {  // 4 floats
        uint32_t component = (m - kMVertexData4F) / 4 & 3;
        a += (m - kMVertexData4F) / 16 * 4;
        last = component == 3;
        a[component] = f;
    } else if (m >= 0x1500 && m < 0x150C) {  // position, 3 floats and w = 1
        last = m == 0x1508;
        a[(m - 0x1500) / 4] = f;
        a[3] = 1;
    } else if (m >= 0x1518 && m < 0x1528) {  // position, 4 floats
        last = m == 0x1524;
        a[(m - 0x1518) / 4] = f;
    } else {
        return;
    }
    if (!g_im_prim) return;
    g_im_mask |= 1u << (a - g_im_attr) / 4;
    // slot 0, the position, completes a vertex
    if (a == g_im_attr && last) g_im_vertices.insert(g_im_vertices.end(), g_im_attr, g_im_attr + kImFloats);
}

// reads the commands pushed since the last call: vertex data between a begin and an end is drawn, visibility tests
// are run, the rest is skipped
void Walk(uint32_t end) {
    if (!g_walk || end < g_walk || end > g_scratch_push + g_scratch_size) return;
    for (uint32_t p = g_walk; p + 4 <= end;) {
        // count in bits 18 to 28, bit 30 keeps the method for every value
        uint32_t head = R32(p);
        uint32_t method = head & 0x1FFC;
        uint32_t n = (head >> 18) & 0x7FF;
        p += 4;
        if ((head & 0xA0030003) || n * 4 > end - p) break;  // anything but a method header
        for (uint32_t i = 0; i < n; i++, p += 4) {
            uint32_t m = head & 0x40000000 ? method : method + i * 4;
            uint32_t v = R32(p);
            ApplyVisibilityMethod(m, v);
            ApplyImmediateMethod(m, v);
        }
    }
    g_walk = end;
}
}  // namespace
}  // namespace d3d

HLE_STDCALL(D3DDevice_DrawVerticesUP, 4) {
    std::lock_guard<DeviceLock> lock(g_lock);
    Walk(Dev(kDevPush));
    DrawUp(a[0], a[1], HostPtr(a[2]), a[3]);
    return 0;
}

static void DrawPushedPrimitive(uint32_t prim, const std::vector<uint32_t>& vertices) {
    uint32_t stride = VertexBytes();
    uint32_t bytes = uint32_t(vertices.size()) * 4;
    if (stride && bytes % stride == 0) {
        DrawUp(prim, bytes / stride, vertices.data(), stride);
    } else {
        LOG_FIRST(8, "d3d: EndPush primitive %u dropped, %u bytes of vertices of %u", prim, bytes, stride);
    }
}

// BeginPush(dwords) hands out room for raw hardware commands, EndPush(end) runs what the title wrote there:
// a primitive between two begin/end writes with its vertices inline, any other method as a simple state.
HLE_STDCALL(D3DDevice_BeginPush, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    g_push_begin = ScratchPush(a[0] * 4);
    return g_push_begin;
}

HLE_STDCALL(D3DDevice_EndPush, 1) {
    std::lock_guard<DeviceLock> lock(g_lock);
    static std::vector<uint32_t> vertices;
    uint32_t prim = 0;
    uint32_t end = a[0];
    for (uint32_t p = g_push_begin; g_push_begin && p + 4 <= end;) {
        // count in bits 18 to 28, bit 30 keeps the method for every value
        uint32_t head = R32(p);
        uint32_t method = head & 0x1FFC;
        uint32_t n = (head >> 18) & 0x7FF;
        p += 4;
        if ((head & 0xA0030003) || n * 4 > end - p) {  // anything but a method header
            LOG_FIRST(8, "d3d: EndPush stops at command %08X, %u bytes before the end", head, end - p);
            break;
        }
        for (uint32_t i = 0; i < n; i++, p += 4) {
            uint32_t m = head & 0x40000000 ? method : method + i * 4;
            uint32_t v = R32(p);
            ApplyVisibilityMethod(m, v);
            if (m == kMInlineArray) {
                if (prim) vertices.push_back(v);
            } else if (m != kMBeginEnd) {
                if (m >> 2 < g_state.simple.size()) {
                    g_state.simple[m >> 2] = v;
                    Mark(g_state.simple[m >> 2]);
                }
            } else if (v) {
                prim = v;
                vertices.clear();
            } else if (prim) {
                DrawPushedPrimitive(prim, vertices);
                prim = 0;
            }
        }
    }
    g_push_begin = 0;
    ScratchPush();
    return a[0];
}

// frame buffer compression tiles are the console's memory controller's business
HLE_STDCALL(D3DDevice_SetTile, 2) { return 0; }

HLE_STDCALL(D3DDevice_Begin, 1) {
    LOG_FIRST(4, "d3d: Begin/End immediate mode is not supported");
    return 0;
}
// the library's End pushes the end of the primitive, here it is drawn
HLE_STDCALL(D3DDevice_End, 0) {
    XDK_REQUIRE("d3d", XDK_KEY(CDevice_Flags));
    std::lock_guard<DeviceLock> lock(g_lock);
    Walk(Dev(kDevPush));
    EndPrimitive();
    SetDev(XDK_CDevice_Flags, Dev(XDK_CDevice_Flags) & ~0x1800u);
    return 0;
}

// [[hook]] behind an End the title inlined
void EndImmediate(X86Context&, uint8_t*) {
    std::lock_guard<DeviceLock> lock(g_lock);
    Walk(Dev(kDevPush));
}
