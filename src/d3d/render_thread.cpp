// The Direct3D 12 backend on a thread of its own. The title's render thread records each call with what the console
// takes at call time (state changes, resource headers, indices, rects) and goes on; vertex, texture and surface memory
// are read when the draw runs, as the console's GPU reads them after the call returns. The XDK's fences, busy checks
// and locks wait for that. The title's thread copies what a draw changed without comparing it with what it sent
// before; the render thread, which has time to spare, does what comparing is left.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef __SWITCH__
#include <arm_neon.h>
#include <switch.h>
#else
#include <windows.h>
#include <smmintrin.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/diag.h"
#include "common/perf_stats.h"
#include "core/log.h"
#include "d3d/const_dirty.h"
#include "d3d/gpu_frame.h"
#include "d3d/same_bytes.h"
#include "gpu/backend.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace gpu {

namespace {

// commands handed over at once, so the render thread keeps close behind and a wait is short
constexpr uint32_t kBatchCommands = 64;

// resource headers the render thread reads: common, data, lock, format, size
constexpr uint32_t kHeaderBytes = 20;
constexpr uint32_t kHeaderSlot = 32;
constexpr uint32_t kHeaderRing = 1u << 20;  // guest memory for header copies; a copy is renewed after half a ring

// The raw capture: a State command's records (an offset in State with these bits, a length, the bytes) are copied
// in, compared with the render thread's state first, or are the resource headers a draw names (Threaded::Apply)
constexpr uint32_t kPlain = 0, kChecked = 1u << 30, kVerified = 2u << 30, kHeaders = 3u << 30, kKind = 3u << 30;
// the header fields of State: textures, palettes, streams, render target and depth
constexpr size_t kSlots = 26;
#if defined(__SWITCH__) && CT_PACK_BINDINGS
// The header mask and Resolve reconstruct every resource pointer. Keep
// strides even for unbound streams, plus both complete target descriptors.
struct PackedBindings {
    uint32_t strides[16];
    Surface rt, zs;
};
static_assert(sizeof(PackedBindings) == 96);
static_assert(sizeof(State::Stream) == 8 && offsetof(State::Stream, stride) == 4);
static_assert(sizeof(State::streams) == 128 && sizeof(State::textures) == 16 && sizeof(State::palettes) == 16);

static inline void UnpackBindings(State& state, const uint8_t* src) {
    state.textures.fill(0);
    state.palettes.fill(0);
    for (size_t i = 0; i < 16; i += 4) {
        uint32x4_t strides;
        std::memcpy(&strides, src + i * 4, sizeof(strides));
        const uint32x4_t zero = vdupq_n_u32(0);
        const uint32x4_t streams[2] = {vzip1q_u32(zero, strides), vzip2q_u32(zero, strides)};
        std::memcpy(state.streams.data() + i, streams, sizeof(streams));
    }
    std::memcpy(&state.rt, src + offsetof(PackedBindings, rt), sizeof(Surface));
    std::memcpy(&state.zs, src + offsetof(PackedBindings, zs), sizeof(Surface));
}
#endif
constexpr uint32_t kSlotBytes = 4 + kHeaderBytes;  // the guest header, its bytes

enum class WaitFor : uint8_t { ReadBack, Resource, Fence, Flush, Copy, Frame, Count };

enum class Op : uint8_t { State, DrawRun, Draw, Clear, Copy, Present, Sync, RecordLate, Flush, Gamma, ClearReport, GetReport };

// A raw draw always has a state delta. Store both in one record and
// reference consecutive records with a single command in the batch.
struct DrawRecord {
    uint32_t data, size;
    int32_t vs, ps;
    uint32_t prim, start, count, indices;
};
static_assert(sizeof(DrawRecord) == 32);

struct Cmd {
    Op op;
    uint32_t a = 0;
    uint32_t b = 0;
    uint32_t c = 0;
    uint32_t d = 0;
    float f = 0;
    // data and size: bytes in Batch::bytes
    uint32_t data = 0;
    uint32_t size = 0;
    // index in Batch::vs / ps: the shader changed
    int32_t vs = -1;
    int32_t ps = -1;
    Surface s1;
    Surface s2;
};

// a batch's bytes, grown without zeroing what is written over at once (std::vector::resize zeroes)
class Bytes {
public:
    size_t size() const { return n_; }
    const uint8_t* data() const { return p_.get(); }
    void clear() { n_ = 0; }
#ifdef __SWITCH__
    // Reserve the worst case once. The writer advances dst over actual records.
    template <class Writer>
    void AppendRecords(size_t limit, Writer write) {
        if (n_ + limit > cap_) Reserve(n_ + limit);
        uint8_t* dst = p_.get() + n_;
        write(dst);
        n_ = size_t(dst - p_.get());
    }
#endif
    // n more bytes at the end, not initialised
    uint8_t* Grow(size_t n) {
        if (n_ + n > cap_) Reserve(n_ + n);
        uint8_t* at = p_.get() + n_;
        n_ += n;
        return at;
    }

private:
    void Reserve(size_t need) {
        size_t cap = std::max({need, cap_ * 2, size_t(64) << 10});
        std::unique_ptr<uint8_t[]> p(new uint8_t[cap]);
        if (n_) std::memcpy(p.get(), p_.get(), n_);
        p_ = std::move(p);
        cap_ = cap;
    }
    std::unique_ptr<uint8_t[]> p_;
    size_t n_ = 0, cap_ = 0;
};

struct Batch {
    uint64_t id = 0;
    std::vector<Cmd> cmds;
    std::vector<DrawRecord> draws;
    unsigned folded = 0;  // commands saved, to preserve the original submission boundaries
    Bytes bytes;
    std::vector<std::shared_ptr<VertexShader>> vs;
    std::vector<std::shared_ptr<PixelShader>> ps;
};

// the plain data in State, around its shader pointers and the resource headers (sent as copies); of the transforms only
// view, projection, texture and world are drawn with, of the simple render states only those src/d3d/d3d12.cpp and
// MakePixelKey read: alpha test to depth offset, the combiner constants and the final combiner constants
struct Range {
    size_t off;
    size_t len;
};
size_t At(const State& s, const void* p) {
    return size_t(static_cast<const uint8_t*>(p) - reinterpret_cast<const uint8_t*>(&s));
}
// Resource headers are aligned; mixing higher address bits avoids mapping
// whole groups of neighbouring allocations onto the same recent-cache slots.
size_t ResourceSlot(uint32_t header) { return ((header >> 4) ^ (header >> 10)) & 63; }

// These snapshots are exactly 20 bytes. Compare them without an out-of-line
// memcmp call or reading beyond a short resource's padded snapshot.
bool SameHeader(const uint8_t* a, const uint8_t* b) {
    uint64_t ax[2], bx[2];
    uint32_t at, bt;
    std::memcpy(ax, a, 16); std::memcpy(bx, b, 16);
    std::memcpy(&at, a + 16, 4); std::memcpy(&bt, b + 16, 4);
    return ((ax[0] ^ bx[0]) | (ax[1] ^ bx[1]) | uint64_t(at ^ bt)) == 0;
}

constexpr Range kRawRanges[] = {
    {offsetof(State, simple) + kMAlphaTestEnable, kMDepthOffset + 4 - kMAlphaTestEnable},
    {offsetof(State, simple) + kMPsConstant0, kMPsAlphaOutputs - kMPsConstant0},
    {offsetof(State, simple) + kMPsFinalConstant0, kMPsFinalConstant1 + 4 - kMPsFinalConstant0},
    {offsetof(State, rs), offsetof(State, textures) - offsetof(State, rs)},
    {offsetof(State, index_buffer), offsetof(State, vs) - offsetof(State, index_buffer)},
    {offsetof(State, scissor_count), offsetof(State, transforms) - offsetof(State, scissor_count)},
    {offsetof(State, light_enable), sizeof(State) - offsetof(State, light_enable)},
};
constexpr Range kRawConstants{offsetof(State, vsc), offsetof(State, rt) - offsetof(State, vsc)};

std::vector<Range> StateRanges() {
    std::vector<Range> ranges(std::begin(kRawRanges), std::end(kRawRanges));
    ranges.insert(ranges.begin() + 5, kRawConstants);
    return ranges;
}

#ifdef __SWITCH__
// The ordinary state ranges are disjoint. Constants and fixed-function
// transforms use separate dirty masks and are emitted independently.
constexpr size_t Capacity(Range r) {
    return r.len + 8 * ((r.off % kStatePiece + r.len + kStatePiece - 1) / kStatePiece);
}
constexpr size_t kRawCapacity = [] {
    size_t bytes = 0;
    for (auto r : kRawRanges) bytes += Capacity(r);
    return bytes;
}();

template <size_t N>
inline void RawRecord(uint8_t*& dst, const uint8_t* now, size_t offset) {
    const uint32_t header[] = {uint32_t(offset), N};
    std::memcpy(dst, header, 8);
    std::memcpy(dst + 8, now + offset, N);
    dst += 8 + N;
}

// Each range has at most two partial pieces. Emit those with constant
// lengths and scan only the set bits for the full interior pieces.
template <Range R>
inline void RawRange(uint8_t*& dst, const uint8_t* now, const uint64_t* marked, size_t& count) {
    constexpr size_t first = R.off / kStatePiece, last = (R.off + R.len - 1) / kStatePiece;
    static_assert(first / 64 == last / 64 && R.len != 0);
    constexpr uint64_t mask = (~0ull << (first % 64)) & (~0ull >> (63 - last % 64));
    uint64_t bits = marked[first / 64] & mask;
    if (!bits) return;
    if constexpr (first == last) {
        RawRecord<R.len>(dst, now, R.off);
        count += R.len;
    } else {
        constexpr size_t lead = R.off % kStatePiece;
        constexpr size_t tail = (R.off + R.len) % kStatePiece;
        if constexpr (lead) {
            constexpr uint64_t start = 1ull << (first % 64);
            if (bits & start) {
                RawRecord<kStatePiece - lead>(dst, now, R.off);
                count += kStatePiece - lead;
            }
            bits &= ~start;
        }
        if constexpr (tail) {
            constexpr uint64_t end = 1ull << (last % 64);
            if (bits & end) {
                RawRecord<tail>(dst, now, last * kStatePiece);
                count += tail;
            }
            bits &= ~end;
        }
        while (bits) {
            size_t piece = first / 64 * 64 + __builtin_ctzll(bits);
            RawRecord<kStatePiece>(dst, now, piece * kStatePiece);
            count += kStatePiece;
            bits &= bits - 1;
        }
    }
}

template <size_t... I>
inline size_t RawPieces(uint8_t*& dst, const uint8_t* now, const uint64_t* marked, std::index_sequence<I...>) {
    size_t count = 0;
    (RawRange<kRawRanges[I]>(dst, now, marked, count), ...);
    return count;
}
#endif

// the fixed function vertex state: transforms, material and lights, read by draws without a vertex program only, so
// sent with those (a vertex program draw leaves them as last sent; the next fixed function draw sends what changed)
std::vector<Range> FixedRanges() {
    static const State s;
    return {
        {At(s, &s.transforms[2]), 2 * sizeof(s.transforms[0])},
        {At(s, &s.transforms[16]), 4 * sizeof(s.transforms[0])},
        {At(s, &s.transforms[256]), sizeof(s.transforms[0])},
        {At(s, &s.material), At(s, &s.light_enable) - At(s, &s.material)},
    };
}

// equal bytes: most of the state is compared on every draw
inline bool Same(const uint8_t* a, const uint8_t* b, size_t n) { return d3d::SameBytes(a, b, n); }

#ifdef __SWITCH__
// the bits where 16 bytes of a and b differ; none set: equal
inline uint8x16_t Diff16(const uint8_t* a, const uint8_t* b) { return veorq_u8(vld1q_u8(a), vld1q_u8(b)); }
inline bool Zero(uint8x16_t d) { return vmaxvq_u32(vreinterpretq_u32_u8(d)) == 0; }

constexpr size_t kPiece = 64;  // bytes compared and sent at once

// equal 64 byte pieces, the scan over the state on every draw
bool SamePiece(const uint8_t* a, const uint8_t* b) {
    uint8x16_t diff = vorrq_u8(vorrq_u8(Diff16(a, b), Diff16(a + 16, b + 16)), vorrq_u8(Diff16(a + 32, b + 32), Diff16(a + 48, b + 48)));
    return Zero(diff);
}
#else
constexpr size_t kPiece = 64;  // bytes compared and sent at once

// equal 64 byte pieces, the scan over the state on every draw
bool SamePiece(const uint8_t* a, const uint8_t* b) {
    __m128i diff = _mm_setzero_si128();
    for (size_t i = 0; i < kPiece; i += 16) {
        __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i));
        __m128i y = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i));
        diff = _mm_or_si128(diff, _mm_xor_si128(x, y));
    }
    return _mm_testz_si128(diff, diff);
}
#endif

// opt-in capture timing on every draw: the counter register on the Switch (steady_clock goes through clock_gettime there)
#ifdef __SWITCH__
uint64_t Tick() { return armGetSystemTick(); }
uint64_t Ns(uint64_t t) { return armTicksToNs(armGetSystemTick() - t); }
#else
using Clock = std::chrono::steady_clock;
uint64_t Tick() { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count()); }
uint64_t Ns(uint64_t t) { return Tick() - t; }
#endif

// The resources the title's thread captured, by guest header: the header's last copy in the ring and the batch that
// last read it. An open addressed table: a draw looks up about ten headers, which std::unordered_map (a division and
// a list walk each) made a good part of the capture. Entries stay, as the maps' did.
struct Resource {
    uint32_t key = 0;   // the guest header, 0 a free slot
    uint32_t at = 0;    // the copy in the ring
    uint64_t made = 0;  // ring position after the copy was written, 0 none yet
    uint64_t use = 0;   // the batch that last read it, 0 none
    uint8_t bytes[kHeaderBytes];
};

// The raw capture: the title's thread keeps only the batch that last read each resource; the copies are the render
// thread's (Threaded::Resolve)
struct ResourceUse {
    uint32_t key = 0;
    uint64_t use = 0;
};

template <typename Entry>
class Table {
public:
    Table() { Rehash(4096); }
    Entry& Get(uint32_t key) {
        for (size_t i = Slot(key);; i = (i + 1) & mask_) {
            Entry& r = slots_[i];
            if (r.key == key) return r;
            if (!r.key) {
                if ((used_ + 1) * 2 > slots_.size()) {
                    Rehash(slots_.size() * 2);
                    return Get(key);
                }
                used_++;
                r.key = key;
                return r;
            }
        }
    }
    const Entry* Find(uint32_t key) const {
        for (size_t i = Slot(key);; i = (i + 1) & mask_) {
            const Entry& r = slots_[i];
            if (r.key == key) return &r;
            if (!r.key) return nullptr;
        }
    }
    size_t size() const { return used_; }

private:
    size_t Slot(uint32_t key) const { return size_t((key * 0x9E3779B1u) >> shift_); }
    void Rehash(size_t n) {
        std::vector<Entry> old = std::move(slots_);
        slots_.assign(n, Entry{});
        mask_ = n - 1;
        shift_ = 32 - __builtin_ctzll(n);
        for (const Entry& r : old)
            if (r.key)
                for (size_t i = Slot(r.key);; i = (i + 1) & mask_)
                    if (!slots_[i].key) {
                        slots_[i] = r;
                        break;
                    }
    }
    std::vector<Entry> slots_;
    size_t mask_ = 0, used_ = 0;
    int shift_ = 0;
};
using Resources = Table<Resource>;

// a header's copy in the maps of the capture by range and CT_VERIFY_STATE
struct HeaderCopy {
    uint32_t at = 0;
    uint64_t made = 0;  // ring position after it was written
    uint8_t bytes[kHeaderBytes];
};

class Threaded;
Threaded* g_threaded = nullptr;  // the one backend, for ParkRenderThread

class Threaded final : public Backend {
    const bool stats_ = perfstats::Enabled();

public:
    explicit Threaded(std::unique_ptr<Backend> inner) : inner_(std::move(inner)), ranges_(StateRanges()), fixed_(FixedRanges()) {
        ring_ = mem::AllocSystem(kHeaderRing, 64);
        static const State st;
        for (size_t i = 0; i < ranges_.size(); i++)
            if (ranges_[i].off == At(st, &st.vsc)) const_range_ = i;
        if (!MakePieces(ranges_, const_range_, state_pieces_) || !MakePieces(fixed_, ~size_t(0), fixed_pieces_)) {
            LOGW("render thread: a state piece meets more than three ranges, the capture walks them range by range");
            old_capture_ = true;
        }
        if (raw_ && !old_capture_ && ring_) {
            render_ring_ = mem::AllocSystem(kHeaderRing, 64);
            for (size_t i = 0; i < 4; i++) {
                slot_off_[i] = uint32_t(At(st, &st.textures[i]));
                slot_off_[4 + i] = uint32_t(At(st, &st.palettes[i]));
            }
            for (size_t i = 0; i < 16; i++) slot_off_[8 + i] = uint32_t(At(st, &st.streams[i].vb));
            slot_off_[24] = uint32_t(At(st, &st.rt.header));
            slot_off_[25] = uint32_t(At(st, &st.zs.header));
        }
        raw_ = raw_ && render_ring_;
        cur_ = NewBatch();
        g_threaded = this;
        std::thread([this] { Run(); }).detach();
    }

    // the render thread stopped between batches, outside the inner backend (whose locks it then holds none of), for
    // good; false when it did not get there within the time
    bool Park(std::chrono::milliseconds within) {
        std::unique_lock lock(m_);
        park_ = true;
        cv_.notify_all();
        return done_cv_.wait_for(lock, within, [&] { return parked_ || exited_; });
    }
    ~Threaded() override {
        {
            std::lock_guard lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        std::unique_lock lock(m_);
        // at exit the worker may be gone mid-batch: then the inner backend is left, not freed under it
        if (!done_cv_.wait_for(lock, std::chrono::milliseconds(500), [&] { return exited_; })) (void)inner_.release();
    }

    bool Init(uint32_t width, uint32_t height) override { return inner_->Init(width, height); }

    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override {
        uint64_t t = stats_ ? Tick() : 0;
        // the headers SendState looks up are the resources the draw reads: their use is set on the same lookup
        const bool fused = !old_capture_ && ring_;
        use_headers_ = fused;
        DrawRecord draw;
        SendState(s, true, raw_ ? &draw : nullptr);
        use_headers_ = false;
        if (stats_) {
            state_ns_ += Ns(t);
            draws_++;
        }
        uint32_t offset = UINT32_MAX;  // Put returns a four-byte aligned offset, including zero
        if (indices) {
            offset = Put(indices, size_t(count) * 2);
            if (stats_) index_bytes_ += size_t(count) * 2;
        }
        if (raw_) {
            draw.prim = prim;
            draw.start = start;
            draw.count = count;
            draw.indices = offset;
            if (cur_->cmds.empty() || cur_->cmds.back().op != Op::DrawRun) {
                Cmd run{Op::DrawRun};
                run.a = uint32_t(cur_->draws.size());
                cur_->cmds.push_back(run);
                ++cur_->folded;
            } else {
                cur_->folded += 2;
            }
            ++cur_->cmds.back().b;
            cur_->draws.push_back(draw);
        } else {
            Cmd c{Op::Draw};
            c.a = prim;
            c.b = start;
            c.c = count;
            c.d = indices != nullptr;
            if (indices) c.data = offset;
            cur_->cmds.push_back(c);
        }
        if (!fused) {
            for (uint32_t tex : s.textures) Use(tex);
            for (uint32_t pal : s.palettes) Use(pal);
            for (const auto& st : s.streams) Use(st.vb);
            Use(s.rt.header);
            Use(s.zs.header);
        }
        Written(s.rt);
        if (cur_->cmds.size() + cur_->folded >= kBatchCommands) Submit();
        if (stats_) {
            uint64_t ns = Ns(t);
            capture_ns_ += ns;
            draw_ns_ += ns;
        }
    }

    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
               uint32_t stencil) override {
        uint64_t t = stats_ ? Tick() : 0;
        SendState(s);
        Cmd c{Op::Clear};
        c.a = count;
        c.b = flags;
        c.c = color;
        c.d = stencil;
        c.f = z;
        if (count && rects) {
            c.data = Put(rects, size_t(count) * 16);
            c.size = count * 16;
        }
        cur_->cmds.push_back(c);
        Use(s.rt.header);
        Use(s.zs.header);
        if (flags & kClearTarget) Written(s.rt);
        if (stats_) capture_ns_ += Ns(t);
    }

    // rects and points are taken now; the copy itself, CPU or GPU, runs in order like the console's
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects,
              uint32_t dst_points, float, float) override {
        uint64_t t = stats_ ? Tick() : 0;
        Cmd c{Op::Copy};
        c.a = count;
        c.b = count && src_rects ? Scratch(kernel::HostPtr(src_rects), count * 16) : 0;
        c.c = count && dst_points ? Scratch(kernel::HostPtr(dst_points), count * 8) : 0;
        c.s1 = src;
        c.s1.header = Header(src.header);
        c.s2 = dst;
        c.s2.header = Header(dst.header);
        cur_->cmds.push_back(c);
        Use(src.header);
        Use(dst.header);
        Written(dst);
        if (stats_) capture_ns_ += Ns(t);
    }

    void Present(const Surface& front) override {
        uint64_t t = stats_ ? Tick() : 0;
        Cmd c{Op::Present};
        c.s1 = front;
        c.s1.header = Header(front.header);
        cur_->cmds.push_back(c);
        Use(front.header);
        // where the capture goes, every 300 frames
        static const bool diag = [] {
            const char* e = std::getenv("CT_PERF_DIAG");
            return e && *e == '1';
        }();
        if (++presents_ % 300 == 0 && draws_ && diag) {
            // raw: the render thread's copies too (read while it counts on: a frame's worth off at most)
            uint64_t render_copies = render_copies_.load(std::memory_order_relaxed);
            header_copies_ += render_copies - render_copies_seen_;
            render_copies_seen_ = render_copies;
            LOGI("render thread: capture per draw %.2f us, of it state %.2f us; %.0f header copies per frame, %.0f index bytes per draw, "
                 "%.0f marked state bytes %s and %.0f state bytes sent per draw; per frame %.0f draws, %.0f header lookups, %.0f batches (%.0f wake-ups), "
                 "%.0f KB captured; %zu resources%s",
                 draw_ns_ / 1e3 / draws_, state_ns_ / 1e3 / draws_, double(header_copies_) / 300, double(index_bytes_) / draws_,
                 double(compared_) / draws_, raw_ ? "copied" : "compared", double(state_bytes_) / draws_, double(draws_) / 300,
                 double(header_lookups_) / 300, double(submits_) / 300, double(wakes_) / 300, double(captured_) / 300 / 1024,
                 old_capture_ ? headers_.size() : raw_ ? uses_.size() : resources_.size(),
                 old_capture_ ? " (the capture by range)" : raw_ ? "" : " (compared)");
            draws_ = draw_ns_ = state_ns_ = header_copies_ = index_bytes_ = compared_ = state_bytes_ = header_lookups_ = submits_ = wakes_ = captured_ = 0;
        }
        if (verify_ && presents_ % 300 == 0)
            LOGI("render thread: state check, %llu captures compared, %llu with differences; resource check, %llu lookups "
                 "compared, %llu with differences",
                 (unsigned long long)verified_, (unsigned long long)mismatches_, (unsigned long long)resources_checked_,
                 (unsigned long long)resource_mismatches_);
        uint64_t id = Submit();
        // the frame's capture time goes out once, not as an atomic add per draw
        if (stats_) {
            g_perf_capture_ns.fetch_add(capture_ns_ + Ns(t), std::memory_order_relaxed);
            capture_ns_ = 0;
        }
        // the title records one frame while the one before it draws
        Wait(last_present_, WaitFor::Frame, nullptr);
        last_present_ = id;
    }

    void Sync(uint32_t data, uint32_t) override { ReadBack(data, false); }

    void SyncLate(uint32_t data) override {
        if (!inner_->DeliverLate(data)) {
            if (diag::Perf()) {
                LOG_FIRST(16, "render thread: no finished copy of %08X for a NOOVERWRITE lock, reading it back now", data);
            }
            written_.insert(data);
            last_written_ = ~0u;
            ReadBack(data, true);
        }
        Cmd c{Op::RecordLate};
        c.a = data;
        cur_->cmds.push_back(c);
    }

    void Flush() override {
        cur_->cmds.push_back(Cmd{Op::Flush});
        Wait(Submit(), WaitFor::Flush, "flush");
    }

    void SetGamma(const uint8_t* ramp) override {
        Cmd c{Op::Gamma};
        c.data = Put(ramp, 768);
        cur_->cmds.push_back(c);
    }

    void ClearReport() override { cur_->cmds.push_back(Cmd{Op::ClearReport}); }
    void GetReport(uint32_t report) override {
        Cmd c{Op::GetReport};
        c.a = report;
        cur_->cmds.push_back(c);
    }

    // A batch is done once the render thread ran it. With zero copy the GPU reads guest memory when it draws: a
    // vertex buffer it drew in place is free only once the GPU is past that frame, and a fence only once the GPU is
    // past its frame when that frame read anything in place
    uint32_t Fence() override { return uint32_t(cur_->id); }
    bool FencePending(uint32_t fence) override { return fence > done_.load() || !GpuDone(FenceFrame(fence)); }
    void WaitFence(uint32_t fence) override {
        Wait(fence, WaitFor::Fence, "fence");
        WaitGpu(FenceFrame(fence));
    }
    bool Busy(uint32_t resource) override {
        uint64_t use = LastUse(resource);
        return use && (use > done_.load() || !GpuDone(ResourceFrame(resource)));
    }
    void WaitResource(uint32_t resource) override {
        uint64_t use = LastUse(resource);
        if (!use) return;
        Wait(use, WaitFor::Resource, "resource");
        WaitGpu(ResourceFrame(resource));
    }

private:
    static constexpr uint64_t kFrameRing = 1u << 16;  // batches remembered with their frame
    // the present number the batch's draws belong to (presents the render thread ran before it)
    uint64_t BatchFrame(uint64_t id) const { return batch_frame_[id & (kFrameRing - 1)].load(std::memory_order_acquire); }
    // the present (+1) the GPU must be past before the CPU may write what the fence or resource covers, 0 none
    uint64_t FenceFrame(uint64_t id) {
#ifdef __SWITCH__
        if (!id || !gpu::ZeroCopyActive() || id + kFrameRing <= next_id_) return 0;
        uint64_t f = BatchFrame(id);
        return gpu::FrameReadInPlace(f) ? f + 1 : 0;
#else
        (void)id;
        return 0;
#endif
    }
    uint64_t ResourceFrame(uint32_t resource) {
#ifdef __SWITCH__
        if (!gpu::ZeroCopyActive()) return 0;
        return gpu::InPlaceFrame(mem::VirtualFromPhysical(kernel::R32(resource + 4)));
#else
        (void)resource;
        return 0;
#endif
    }
    bool GpuDone(uint64_t frame1) {
#ifdef __SWITCH__
        return !frame1 || gpu::GpuFrameDone(frame1 - 1);
#else
        (void)frame1;
        return true;
#endif
    }
    // until the GPU drew present frame1 - 1; one not presented yet is drawn by a flush
    void WaitGpu(uint64_t frame1) {
#ifdef __SWITCH__
        if (GpuDone(frame1)) return;
        uint64_t f = frame1 - 1;
        if (f >= presents_run_.load()) {
            cur_->cmds.push_back(Cmd{Op::Flush});
            Wait(Submit(), WaitFor::Flush, "zero copy flush");
        } else {
            gpu::WaitGpuFrame(f);
        }
#else
        (void)frame1;
#endif
    }

    Batch* NewBatch() {
        Batch* b;
        {
            std::lock_guard lock(m_);
            if (free_.empty()) {
                b = new Batch;
            } else {
                b = free_.back();
                free_.pop_back();
            }
        }
        b->id = ++next_id_;
        return b;
    }

    uint32_t Put(const void* p, size_t n) {
        size_t size = cur_->bytes.size();
        size_t at = (size + 3) & ~size_t(3);
        uint8_t* to = cur_->bytes.Grow(at - size + n) + (at - size);
        std::memcpy(to, p, n);
        return uint32_t(at);
    }

    void ReadBack(uint32_t data, bool late) {
        // only surfaces the GPU wrote since the last read-back hold anything newer than guest memory
        last_written_ = ~0u;
        if (!written_.erase(data)) return;
        if (stats_) (late ? g_perf_sync_late : g_perf_sync_block)++;
        if (diag::Perf() && logged_.insert(uint64_t(data) << 1 | (late ? 1 : 0)).second) {
            const char* why = late ? "a NOOVERWRITE lock without a finished copy" : "a lock / BlockOnResource";
            LOGI("render thread: read-back of %08X for %s", data, why);
        }
        Cmd c{Op::Sync};
        c.a = data;
        cur_->cmds.push_back(c);
        Wait(Submit(), WaitFor::ReadBack, "read-back");
    }

    // bytes the render thread reads through a guest address, in the header ring
    uint32_t Scratch(const void* p, uint32_t n) { return RingCopy(ring_, ring_pos_, p, n); }
    static uint32_t RingCopy(uint32_t ring, uint64_t& pos, const void* p, uint32_t n) {
        uint32_t size = (n + kHeaderSlot - 1) & ~(kHeaderSlot - 1);
        if (pos % kHeaderRing + size > kHeaderRing) pos += kHeaderRing - pos % kHeaderRing;
        uint32_t at = ring + uint32_t(pos % kHeaderRing);
        pos += size;
        std::memcpy(kernel::HostPtr(at), p, n);
        return at;
    }

    // A header as it is now. The console's push buffer takes a texture's format and address, and a surface's or vertex
    // buffer's address, when they are set; the title points the same header elsewhere before the GPU gets there.
    uint32_t Header(uint32_t header) {
        if (!header || !ring_) return header;
        // vertex buffer, index buffer and palette headers are 12 bytes: reading 20 can run off the end of the heap
        const uint32_t type = kernel::R32(header) & 0x70000;  // 0 vertex, 0x10000 index, 0x30000 palette
        uint8_t now[kHeaderBytes];
        if (type < 0x20000 || type == 0x30000) {
            std::memcpy(now, kernel::HostPtr(header), 12);
            std::memset(now + 12, 0, kHeaderBytes - 12);
        } else {
            std::memcpy(now, kernel::HostPtr(header), kHeaderBytes);
        }
        if (stats_) header_lookups_++;
        const uint64_t copies = header_copies_, pos = ring_pos_;
        uint32_t at;
        if (!old_capture_) {
            Resource& c = resources_.Get(header);
            if (use_headers_) {
                c.use = cur_->id;
                if (verify_) check_use_[header] = cur_->id;
            }
            if (!(c.made && SameHeader(c.bytes, now) && ring_pos_ - c.made < kHeaderRing / 2)) {
                c.at = Scratch(now, kHeaderBytes);
                if (stats_ || verify_) header_copies_++;
                c.made = ring_pos_;
                std::memcpy(c.bytes, now, kHeaderBytes);
            }
            at = c.at;
        } else {
            at = LegacyHeader(header, now);
        }
        if (verify_) CheckHeader(check_headers_, header, now, at, header_copies_ != copies, pos, ring_pos_);
        return at;
    }

    // the capture by range (old_capture_): the std::unordered_map lookups, behind a small cache of recent ones
    uint32_t LegacyHeader(uint32_t header, const uint8_t* now) {
        Recent<HeaderCopy>& r = recent_headers_[ResourceSlot(header)];
        HeaderCopy& c = r.key == header ? *r.value : headers_[header];
        r = {header, &c};
        if (c.made && SameHeader(c.bytes, now) && ring_pos_ - c.made < kHeaderRing / 2) return c.at;
        c.at = Scratch(now, kHeaderBytes);
        if (stats_ || verify_) header_copies_++;
        c.made = ring_pos_;
        std::memcpy(c.bytes, now, kHeaderBytes);
        return c.at;
    }

    // CT_VERIFY_STATE=1: the copy the maps of before would have handed out, against the table's (the ring position
    // decides alike in both: a different copy means the table found another header's entry, or none)
    // made: Header wrote a new copy; pos: the ring position before it did, after: after it. With the raw capture the
    // render thread's Resolve checks its copies against maps of its own
    void CheckHeader(std::unordered_map<uint32_t, HeaderCopy>& maps, uint32_t header, const uint8_t* now, uint32_t at,
                     bool made, uint64_t pos, uint64_t after) {
        HeaderCopy& c = maps[header];
        bool reuse = c.made && SameHeader(c.bytes, now) && pos - c.made < kHeaderRing / 2;
        resources_checked_++;
        if (reuse == made || (reuse && c.at != at)) {
            resource_mismatches_++;
            LOG_FIRST(16, "render thread: resource check: header %08X copy %08X (%s), the maps' %08X (%s)", header, at,
                      made ? "new" : "kept", c.at, reuse ? "kept" : "new");
        }
        if (made) {
            c.at = at;
            c.made = after;
            std::memcpy(c.bytes, now, kHeaderBytes);
        }
    }

    // a field of the render thread's State, when it differs from what was sent
    void Delta(const void* field, const void* value, size_t n) {
        uint8_t* sent = reinterpret_cast<uint8_t*>(&sent_) + At(sent_, field);
        if (Same(sent, static_cast<const uint8_t*>(value), n)) return;
        StoreDelta(field, value, n);
    }

    // SendRange already compared a full piece; avoid scanning changed bytes twice.
    void StoreDelta(const void* field, const void* value, size_t n) {
        uint8_t* sent = reinterpret_cast<uint8_t*>(&sent_) + At(sent_, field);
        std::memcpy(sent, value, n);
        uint32_t head[2] = {uint32_t(At(sent_, field)), uint32_t(n)};
        uint8_t* to = cur_->bytes.Grow(8 + n);
        std::memcpy(to, head, 8);
        std::memcpy(to + 8, value, n);
    }

    // A word of marks (const_dirty.h), cleared. The marks are made on the thread that calls D3D, the one capturing here
    // (a draw holds d3d8.cpp's lock): what was read is cleared with a plain store, not an exclusive pair, and nothing
    // is written when nothing was marked
    static uint64_t Take(std::atomic<uint64_t>& w) {
        uint64_t v = w.load(std::memory_order_relaxed);
        if (!v) return 0;
        w.store(0, std::memory_order_relaxed);
        return v;
    }

    // the pieces of a range that changed, the last one shorter when the range ends inside it
    void SendRange(const uint8_t* now, const Range& r) {
        const uint8_t* sent = reinterpret_cast<const uint8_t*>(&sent_);
        size_t off = r.off;
        size_t end = r.off + r.len;
        for (; off + kPiece <= end; off += kPiece) {
            if (!SamePiece(sent + off, now + off)) StoreDelta(sent + off, now + off, kPiece);
        }
        if (off < end) Delta(sent + off, now + off, end - off);
    }

    // Reserve all full records for this mask together. Each copy has a
    // constant size and the same offset/length header as Emit. Ranges
    // are disjoint, so partial pieces can follow the full ones.
    void EmitFull(const uint8_t* now, size_t base, uint64_t mask) {
        static_assert(kStatePiece == kConstPiece);
        if (!mask) return;
        constexpr size_t stride = 8 + kStatePiece;
        uint8_t* dst = cur_->bytes.Grow(stride * __builtin_popcountll(mask));
        do {
            size_t off = base + __builtin_ctzll(mask) * kStatePiece;
            uint32_t header[2] = {uint32_t(off), kStatePiece};
            std::memcpy(dst, header, 8);
            std::memcpy(dst + 8, now + off, kStatePiece);
            dst += stride;
        } while ((mask &= mask - 1) != 0);
    }

    // the constant range's pieces d3d8.cpp marked written (const_dirty.h); every 1024th time the whole range is
    // compared too, and a change nothing marked is logged
    void SendConstants(const uint8_t* now, const Range& r) {
        uint64_t dirty = Take(g_const_dirty);
        if (raw_) {
            size_t full = r.len / kConstPiece;
            uint64_t mask = full >= 64 ? ~0ull : (1ull << full) - 1;
            EmitFull(now, r.off, dirty & mask);
            dirty &= ~mask;
        }
        const uint8_t* sent = reinterpret_cast<const uint8_t*>(&sent_);
        for (; dirty; dirty &= dirty - 1) {
            size_t off = r.off + size_t(__builtin_ctzll(dirty)) * kConstPiece;
            if (off >= r.off + r.len) break;
            size_t n = std::min(kConstPiece, r.off + r.len - off);
            if (raw_) Emit(now, off, n);
            else if (n == kPiece ? !SamePiece(sent + off, now + off) : !Same(sent + off, now + off, n))
                StoreDelta(sent + off, now + off, n);
        }
        if (verify_ || ++const_checks_ % 1024) return;
        // raw: the render thread compares it with its state and logs what differs
        if (raw_) return Emit(now, r.off, r.len, kChecked);
        size_t before = cur_->bytes.size();
        SendRange(now, r);
        if (cur_->bytes.size() != before)
            LOG_FIRST(4, "render thread: constants written without MarkConstants (%zu bytes)", cur_->bytes.size() - before);
    }

    // the pieces of a range d3d8.cpp marked (const_dirty.h), compared and sent where they changed
    void SendMarked(const uint8_t* now, const Range& r, const uint64_t* marked) {
        const uint8_t* sent = reinterpret_cast<const uint8_t*>(&sent_);
        size_t end = r.off + r.len;
        size_t first = r.off / kStatePiece, last = (end - 1) / kStatePiece;
        for (size_t w = first / 64; w <= last / 64; w++) {
            uint64_t m = marked[w];
            if (w == first / 64) m &= ~0ull << (first % 64);
            if (w == last / 64 && last % 64 != 63) m &= (2ull << (last % 64)) - 1;
            for (; m; m &= m - 1) {
                size_t piece = (w * 64 + size_t(__builtin_ctzll(m))) * kStatePiece;
                size_t a = std::max(r.off, piece), n = std::min(end, piece + kStatePiece) - a;
                if (stats_) compared_ += n;
                if (n == kPiece ? !SamePiece(sent + a, now + a) : !Same(sent + a, now + a, n))
                    StoreDelta(sent + a, now + a, n);
            }
        }
    }

    // The marked pieces of a list of ranges, by piece: each piece's parts inside the ranges (a piece across a range's
    // end holds a part of each range it meets), and a mask of the pieces with any. SendPieces walks the marked words
    // once, where SendMarked walks them range by range; it compares and sends the same parts.
    struct Piece {
        uint8_t n = 0;
        uint32_t off[3], len[3];
    };
    struct Pieces {
        uint64_t mask[kStateWords] = {};
        uint64_t full[kStateWords] = {};
        std::vector<Piece> piece = std::vector<Piece>(kStateWords * 64);
    };
    static bool MakePieces(const std::vector<Range>& ranges, size_t skip, Pieces& p) {
        for (size_t i = 0; i < ranges.size(); i++) {
            if (i == skip) continue;
            const Range& r = ranges[i];
            for (size_t piece = r.off / kStatePiece; piece * kStatePiece < r.off + r.len; piece++) {
                size_t a = std::max(r.off, piece * kStatePiece), n = std::min(r.off + r.len, (piece + 1) * kStatePiece) - a;
                Piece& q = p.piece[piece];
                if (q.n == 3) return false;
                q.off[q.n] = uint32_t(a);
                q.len[q.n] = uint32_t(n);
                q.n++;
                if (n == kStatePiece) p.full[piece / 64] |= 1ull << (piece % 64);
                p.mask[piece / 64] |= 1ull << (piece % 64);
            }
        }
        return true;
    }
    // raw (raw_): copied as they are, without the comparison against sent_
    template <bool raw>
    void SendPieces(const uint8_t* now, const uint64_t* marked, const Pieces& p) {
        const uint8_t* sent = reinterpret_cast<const uint8_t*>(&sent_);
        for (size_t w = 0; w < kStateWords; w++) {
            uint64_t bits = marked[w] & p.mask[w];
            if (!bits) continue;
            if (raw) {
                uint64_t full = bits & p.full[w];
                if (stats_) compared_ += kStatePiece * __builtin_popcountll(full);
                EmitFull(now, w * 64 * kStatePiece, full);
                bits &= ~full;
            }
            for (uint64_t m = bits; m; m &= m - 1) {
                const Piece& q = p.piece[w * 64 + size_t(__builtin_ctzll(m))];
                for (uint32_t k = 0; k < q.n; k++) {
                    size_t a = q.off[k], n = q.len[k];
                    if (stats_) compared_ += n;
                    if (raw) Emit(now, a, n);
                    else if (n == kPiece ? !SamePiece(sent + a, now + a) : !Same(sent + a, now + a, n))
                        StoreDelta(sent + a, now + a, n);
                }
            }
        }
    }

    // CT_VERIFY_STATE=1: the state as the full comparison would have sent it, against what the marked pieces sent
    void VerifyState(const State& s, bool fixed) {
        const uint8_t* now = reinterpret_cast<const uint8_t*>(&s);
        uint8_t* full = reinterpret_cast<uint8_t*>(check_.get());
        const uint8_t* sent = reinterpret_cast<const uint8_t*>(&sent_);
        for (const Range& r : ranges_) std::memcpy(full + r.off, now + r.off, r.len);
        if (fixed)
            for (const Range& r : fixed_) std::memcpy(full + r.off, now + r.off, r.len);
        verified_++;
        auto check = [&](const Range& r) {
            if (Same(full + r.off, sent + r.off, r.len)) return true;
            size_t i = 0;
            while (full[r.off + i] == sent[r.off + i]) i++;
            LOG_FIRST(16, "render thread: state check: byte %zu of State differs (range at %zu), %s draw %llu",
                      r.off + i, r.off, fixed ? "fixed function" : "program or clear", (unsigned long long)verified_);
            return false;
        };
        bool same = true;
        for (const Range& r : ranges_) same &= check(r);
        for (const Range& r : fixed_) same &= check(r);
        if (!same) {
            mismatches_++;
            // sent as the full comparison would, so the draw is right and one miss is counted once
            for (const Range& r : ranges_) SendRange(now, r);
            if (fixed)
                for (const Range& r : fixed_) SendRange(now, r);
        }
    }

    // what changed since the last command: the marked pieces of the plain data, every 1024th time all of it compared
    // too (a change nothing marked is logged)
    void SendState(const State& s, bool fixed = false, DrawRecord* draw = nullptr) {
        const uint8_t* now = reinterpret_cast<const uint8_t*>(&s);
        Cmd c{Op::State};
        size_t first = cur_->bytes.size();
        uint64_t marked[kStateWords];
        for (size_t w = 0; w < kStateWords; w++) {
            marked[w] = Take(g_state_dirty[w]);
            fixed_marked_[w] |= marked[w];
        }
        // Clear and the like read none of the fixed function state; a draw with a vertex program neither
        bool prog = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
        bool send_fixed = fixed && !prog;
        // not while verifying, where a miss is to show
        bool all = !verify_ && !(++state_checks_ % 1024);
        if (raw_) {
            SendConstants(now, ranges_[const_range_]);
#ifdef __SWITCH__
            cur_->bytes.AppendRecords(kRawCapacity, [&](uint8_t*& dst) {
                const auto bytes = RawPieces(dst, now, marked, std::make_index_sequence<std::size(kRawRanges)>{});
                if (stats_) compared_ += bytes;
            });
#else
            SendPieces<true>(now, marked, state_pieces_);
#endif
            if (send_fixed) {
                SendPieces<true>(now, fixed_marked_, fixed_pieces_);
                std::fill(std::begin(fixed_marked_), std::end(fixed_marked_), 0);
            }
            // the full comparison and the check are the render thread's, against its state (Apply)
            if (all || verify_) {
                for (const Range& r : ranges_)
                    if (verify_ || r.off != At(s, &s.vsc)) Emit(now, r.off, r.len, verify_ ? kVerified : kChecked);
                if (send_fixed)
                    for (const Range& r : fixed_) Emit(now, r.off, r.len, verify_ ? kVerified : kChecked);
            }
            SendResources(s);
            SendShaders(s, c);
            c.data = uint32_t(first);
            c.size = uint32_t(cur_->bytes.size() - first);
            if (stats_) state_bytes_ += c.size;
            if (draw) {
                draw->data = c.data;
                draw->size = c.size;
                draw->vs = c.vs;
                draw->ps = c.ps;
            } else {
                cur_->cmds.push_back(c);
            }
            return;
        }
        if (!old_capture_) {
            SendConstants(now, ranges_[const_range_]);
            SendPieces<false>(now, marked, state_pieces_);
            if (send_fixed) {
                SendPieces<false>(now, fixed_marked_, fixed_pieces_);
                std::fill(std::begin(fixed_marked_), std::end(fixed_marked_), 0);
            }
        } else {
            for (const Range& r : ranges_) {
                if (r.off == At(s, &s.vsc)) SendConstants(now, r);
                else SendMarked(now, r, marked);
            }
            if (send_fixed) {
                for (const Range& r : fixed_) SendMarked(now, r, fixed_marked_);
                std::fill(std::begin(fixed_marked_), std::end(fixed_marked_), 0);
            }
        }
        if (all) {
            size_t full_from = cur_->bytes.size();
            for (const Range& r : ranges_)
                if (r.off != At(s, &s.vsc)) SendRange(now, r);
            if (send_fixed)
                for (const Range& r : fixed_) SendRange(now, r);
            if (cur_->bytes.size() != full_from)
                LOG_FIRST(4, "render thread: state written without MarkState (%zu bytes)", cur_->bytes.size() - full_from);
        }
        if (verify_) VerifyState(s, send_fixed);
        std::array<uint32_t, 4> textures;
        for (size_t i = 0; i < 4; i++) textures[i] = Header(s.textures[i]);
        Delta(&sent_.textures, &textures, sizeof(textures));
        std::array<uint32_t, 4> palettes;
        for (size_t i = 0; i < 4; i++) palettes[i] = Header(s.palettes[i]);
        Delta(&sent_.palettes, &palettes, sizeof(palettes));
        auto streams = s.streams;
        for (auto& st : streams) st.vb = Header(st.vb);
        Delta(&sent_.streams, &streams, sizeof(streams));
        Surface rt = s.rt;
        Surface zs = s.zs;
        rt.header = Header(rt.header);
        zs.header = Header(zs.header);
        Delta(&sent_.rt, &rt, sizeof(rt));
        Delta(&sent_.zs, &zs, sizeof(zs));
        SendShaders(s, c);
        if (cur_->bytes.size() == first && c.vs < 0 && c.ps < 0) return;
        c.data = uint32_t(first);
        c.size = uint32_t(cur_->bytes.size() - first);
        if (stats_) state_bytes_ += c.size;
        cur_->cmds.push_back(c);
    }

    // the raw capture: n bytes of the state at off, as they are; kind: a plain copy, or one the render thread compares
    // with its state first (Apply)
    void Emit(const uint8_t* now, size_t off, size_t n, uint32_t kind = kPlain) {
        uint8_t* to = cur_->bytes.Grow(8 + n);
        uint32_t head[2] = {uint32_t(off) | kind, uint32_t(n)};
        std::memcpy(to, head, 8);
        std::memcpy(to + 8, now + off, n);
    }

    // the raw capture: the resource fields as they are (textures, palettes and streams, then the targets), and a copy of
    // each header they name, which the render thread puts in a ring of its own where it changed (Resolve). A draw's
    // headers are the resources it reads: their use is set here
    void SendResources(const State& s) {
        const uint8_t* now = reinterpret_cast<const uint8_t*>(&s);
#ifdef __SWITCH__
        // Fold four groups of stream pointers and the texture and palette arrays into
        // disjoint slot bits. The odd words in each stream are strides.
        static_assert(sizeof(State::Stream) == 8 && offsetof(State::Stream, vb) == 0);
        const uint32x4_t bits = {1, 2, 4, 8};
        auto present = [](uint32x4_t x) { return vtstq_u32(x, x); };
#if CT_PACK_BINDINGS
        PackedBindings packed;
#endif
        auto streams = [&](unsigned i) {
            uint32x4_t pair[2];
            std::memcpy(pair, s.streams.data() + i, sizeof(pair));
#if CT_PACK_BINDINGS
            vst1q_u32(packed.strides + i, vuzp2q_u32(pair[0], pair[1]));
#endif
            return present(vuzp1q_u32(pair[0], pair[1]));
        };
        uint32x4_t v = present(vld1q_u32(s.textures.data())) & bits;
        v |= present(vld1q_u32(s.palettes.data())) & (bits << 4);
        v |= streams(0) & (bits << 8);
        v |= streams(4) & (bits << 12);
        v |= streams(8) & (bits << 16);
        v |= streams(12) & (bits << 20);
        uint32_t mask = vaddvq_u32(v) | (uint32_t(s.rt.header != 0) << 24) | (uint32_t(s.zs.header != 0) << 25);
#if CT_PACK_BINDINGS
        packed.rt = s.rt;
        packed.zs = s.zs;
        uint32_t n = uint32_t(__builtin_popcount(mask));
        if (stats_) header_lookups_ += n;
        uint8_t* to = cur_->bytes.Grow(12 + sizeof(PackedBindings) + n * kSlotBytes);
#else
        // Reserve all three records together and keep the same wire format.
        constexpr uint32_t bindings = offsetof(State, textures), targets = offsetof(State, rt);
        constexpr uint32_t bindingBytes = offsetof(State, index_buffer) - bindings;
        constexpr uint32_t targetBytes = 2 * sizeof(Surface);
        uint32_t n = uint32_t(__builtin_popcount(mask));
        if (stats_) header_lookups_ += n;
        uint8_t* to = cur_->bytes.Grow(28 + bindingBytes + targetBytes + n * kSlotBytes);
        const uint32_t first[] = {bindings, bindingBytes}, second[] = {targets, targetBytes};
        std::memcpy(to, first, 8);
        std::memcpy(to + 8, now + bindings, bindingBytes);
        to += 8 + bindingBytes;
        std::memcpy(to, second, 8);
        std::memcpy(to + 8, now + targets, targetBytes);
        to += 8 + targetBytes;
#endif
#else
        Emit(now, At(s, &s.textures), At(s, &s.index_buffer) - At(s, &s.textures));
        Emit(now, At(s, &s.rt), 2 * sizeof(Surface));
        uint32_t keys[kSlots];
        for (size_t i = 0; i < 4; i++) {
            keys[i] = s.textures[i];
            keys[4 + i] = s.palettes[i];
        }
        for (size_t i = 0; i < 16; i++) keys[8 + i] = s.streams[i].vb;
        keys[24] = s.rt.header;
        keys[25] = s.zs.header;
        uint32_t mask = 0;
        for (size_t i = 0; i < kSlots; i++) mask |= uint32_t(keys[i] != 0) << i;
        uint32_t n = uint32_t(__builtin_popcount(mask));
        if (stats_) header_lookups_ += n;
        uint8_t* to = cur_->bytes.Grow(12 + n * kSlotBytes);
#endif
#if defined(__SWITCH__) && CT_PACK_BINDINGS
        uint32_t head[3] = {kHeaders, 4 + uint32_t(sizeof(PackedBindings)) + n * kSlotBytes, mask};
        std::memcpy(to, head, 12);
        std::memcpy(to + 12, &packed, sizeof(packed));
        to += 12 + sizeof(packed);
#else
        uint32_t head[3] = {kHeaders, 4 + n * kSlotBytes, mask};
        std::memcpy(to, head, 12);
        to += 12;
#endif
        const uint64_t id = cur_->id;
        for (; mask; mask &= mask - 1, to += kSlotBytes) {
            const uint32_t slot = uint32_t(__builtin_ctz(mask));
#ifdef __SWITCH__
            uint32_t header;
            std::memcpy(&header, now + slot_off_[slot], sizeof(header));
#else
            uint32_t header = keys[slot];
#endif
            const uint8_t* g = static_cast<const uint8_t*>(kernel::HostPtr(header));
            std::memcpy(to, &header, 4);
            // vertex buffer, index buffer and palette headers are 12 bytes (Header)
            uint32_t common;
            std::memcpy(&common, g, 4);
            const uint32_t type = common & 0x70000;
            if (type < 0x20000 || type == 0x30000) {
                std::memcpy(to + 4, g, 12);
                std::memset(to + 16, 0, kHeaderBytes - 12);
            } else {
                std::memcpy(to + 4, g, kHeaderBytes);
            }
            if (use_headers_) {
                // the slot's resource set to this batch already (by an earlier draw of the batch): its entry holds
                // the batch, as nothing sets an older one
                if (slot_key_[slot] != header || slot_batch_[slot] != id) {
                    uses_.Get(header).use = id;
                    slot_key_[slot] = header;
                    slot_batch_[slot] = id;
                }
                if (verify_) check_use_[header] = id;
            }
        }
    }
    // SendResources' last use set by slot: the header and the batch
    uint32_t slot_key_[kSlots] = {};
    uint64_t slot_batch_[kSlots] = {};

    void SendShaders(const State& s, Cmd& c) {
        // the shaders by pointer: the batch's reference keeps the one sent alive until the render thread takes it over,
        // so its address is not handed out again while it is the one sent
        if (s.vs.get() != sent_vs_) {
            sent_vs_ = s.vs.get();
            c.vs = int32_t(cur_->vs.size());
            cur_->vs.push_back(s.vs);
        }
        if (s.ps.get() != sent_ps_) {
            sent_ps_ = s.ps.get();
            c.ps = int32_t(cur_->ps.size());
            cur_->ps.push_back(s.ps);
        }
    }

    bool use_headers_ = false;  // Draw's SendState: Header also sets the resource's use
    // The shaders sent, by pointer, and the batch's references moved into the render thread's State rather than copied:
    // each copy and release is an atomic on a count both threads change
    const VertexShader* sent_vs_ = nullptr;
    const PixelShader* sent_ps_ = nullptr;
    // the capture as it was (each range's marked words walked apart, std::unordered_map lookups, two lock round trips
    // per batch), when the state's pieces cannot be made
    bool old_capture_ = false;
    size_t const_range_ = 0;  // ranges_' constants
    Pieces state_pieces_, fixed_pieces_;
    uint64_t const_checks_ = 0, state_checks_ = 0;
    uint64_t fixed_marked_[kStateWords] = {};  // marked pieces the fixed function ranges have not sent yet
    const bool verify_ = [] {
        const char* e = std::getenv("CT_VERIFY_STATE");
        return e && *e == '1';
    }();
    std::unique_ptr<State> check_{verify_ ? new State : nullptr};  // CT_VERIFY_STATE: the full comparison's sent state
    // CT_VERIFY_STATE's totals; with the raw capture the render thread's (Apply, Resolve)
    std::atomic<uint64_t> verified_{0}, mismatches_{0};
    // Without the render thread's header ring (raw_ false), the capture compares the marked pieces and the resource
    // headers with what it sent (sent_, the headers' copies) and sends what changed. Otherwise it copies them as they
    // are and the render thread
    // takes the copies in: the state's pieces replace its own (the backend reads the whole state on each draw, a piece
    // sent again changes nothing), the headers go through its own copies (Resolve); the title's thread keeps only each
    // resource's last use (uses_)
    bool raw_ = true;
    Table<ResourceUse> uses_;

    // resources by guest header: the batch that last read them

    void Use(uint32_t header) {
        if (!header) return;
        if (verify_) check_use_[header] = cur_->id;
        if (raw_) {
            uses_.Get(header).use = cur_->id;
            return;
        }
        if (!old_capture_) {
            resources_.Get(header).use = cur_->id;
            return;
        }
        Recent<uint64_t>& r = recent_uses_[ResourceSlot(header)];
        if (r.key != header) r = {header, &last_use_[header]};
        *r.value = cur_->id;
    }
    // the batch that last read the resource, 0 none
    uint64_t LastUse(uint32_t resource) {
        uint64_t use;
        if (raw_) {
            const ResourceUse* r = uses_.Find(resource);
            use = r ? r->use : 0;
        } else if (!old_capture_) {
            const Resource* r = resources_.Find(resource);
            use = r ? r->use : 0;
        } else {
            auto it = last_use_.find(resource);
            use = it == last_use_.end() ? 0 : it->second;
        }
        if (verify_) {
            auto it = check_use_.find(resource);
            resources_checked_++;
            if ((it == check_use_.end() ? 0 : it->second) != use) {
                resource_mismatches_++;
                LOG_FIRST(16, "render thread: resource check: %08X last read by batch %llu, the maps' %llu", resource,
                          (unsigned long long)use, (unsigned long long)(it == check_use_.end() ? 0 : it->second));
            }
        }
        return use;
    }
    void Written(const Surface& s) {
        // most draws go to the target the last one did: the set is touched when it changes
        if (!s.header || s.data == last_written_) return;
        last_written_ = s.data;
        written_.insert(mem::VirtualFromPhysical(s.data));
    }

    uint64_t Submit() {
        uint64_t id = cur_->id;
        // taken before the hand-over: the render thread may run the batch and clear it as soon as it is queued
        const size_t bytes = cur_->bytes.size() + cur_->cmds.size() * sizeof(Cmd) +
                             cur_->draws.size() * sizeof(DrawRecord);
        bool wake;
        Batch* next = nullptr;
        {
            std::lock_guard lock(m_);
            queue_.push_back(cur_);
            wake = sleeping_;
            // the next batch in the same round trip: the render thread just woken takes the lock next, and a second
            // one here would mostly wait for it
            if (!old_capture_ && !free_.empty()) {
                next = free_.back();
                free_.pop_back();
            }
        }
        if (stats_) submits_++;
        if (stats_) captured_ += bytes;
        // a render thread still busy takes the batch without the wake-up call
        if (wake) {
            cv_.notify_one();
            if (stats_) wakes_++;
        }
        if (old_capture_) {
            cur_ = NewBatch();
        } else {
            cur_ = next ? next : new Batch;
            cur_->id = ++next_id_;
        }
        return id;
    }

    void Wait(uint64_t id, WaitFor kind, const char* why) {
        if (!id || done_.load() >= id) return;
        if (id >= cur_->id) id = Submit();
        uint64_t t = stats_ ? Tick() : 0;
        {
            std::unique_lock lock(m_);
            done_cv_.wait(lock, [&] { return done_.load() >= id; });
        }
        if (!stats_) return;
        uint64_t ns = Ns(t);
        g_perf_wait_ns += ns;
        g_perf_wait_kind_ns[size_t(kind)] += ns;
        if (why) {
            g_perf_waits++;
            if (diag::Perf()) LOG_FIRST(32, "render thread: the title waited %.2f ms for a %s", ns / 1e6, why);
        }
    }

#ifdef __SWITCH__
    // the one core the SDK's placement (XBE_PIN, runtime/kernel/threads.cpp) gives every guest thread, -1 when they
    // are spread (split, or the process's whole mask)
    static int GuestCore() {
        const char* pin = std::getenv("XBE_PIN");
        if (!pin) return 1;
        if (std::strncmp(pin, "guest", 5)) return -1;
        return pin[5] == ':' ? std::atoi(pin + 6) : 1;
    }
#endif

    void Run() {
#ifdef __SWITCH__
        // Core 2 alone, above the runtime's own threads there (clock, timers, the film decoder: libnx's 0x3B, the
        // priority Horizon time slices): with the process's whole mask Horizon could move it to an idle core 1 while
        // the game thread waited, which then queued behind it at the same priority, and on core 2 it shared slices
        // of 10 ms with those threads. Below the sound output (0x24, core 0). Only when the guest threads all share
        // one other core: a placement that spreads them (or puts them on core 2) would have guest threads on core 2
        // stall behind it, so that one keeps the old placement (core 2 preferred, any core, libnx's priority)
        u64 mask = 0;
        svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
        bool own = GuestCore() >= 0 && GuestCore() != 2 && (mask >> 2 & 1);
        if (own) {
            Result rc = svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);
            if (R_SUCCEEDED(rc)) rc = svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C);
            s32 prio = 0;
            svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
            LOGI("render thread: core 2 alone, priority 0x%X%s", prio, R_SUCCEEDED(rc) ? "" : " (placement refused)");
        } else if (mask >> 2 & 1) {
            svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, u32(mask));
        }
#else
        using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
        if (auto set = reinterpret_cast<SetDescription>(
                reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"))))
            set(GetCurrentThread(), L"render");
#endif
        for (;;) {
            Batch* b;
            {
                std::unique_lock lock(m_);
                sleeping_ = true;
                cv_.wait(lock, [&] { return stop_ || park_ || !queue_.empty(); });
                sleeping_ = false;
                if (park_) {
                    parked_ = true;
                    done_cv_.notify_all();
                    lock.unlock();
                    for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
                }
                if (queue_.empty()) break;
                b = queue_.front();
                queue_.pop_front();
            }
            batch_frame_[b->id & (kFrameRing - 1)].store(presents_run_.load(), std::memory_order_release);
            for (const Cmd& c : b->cmds) Execute(*b, c);
            uint64_t id = b->id;
            b->draws.clear();
            b->folded = 0;
            b->cmds.clear();
            b->bytes.clear();
            b->vs.clear();
            b->ps.clear();
            {
                std::lock_guard lock(m_);
                free_.push_back(b);
                done_.store(id);
            }
            done_cv_.notify_all();
        }
        std::lock_guard lock(m_);
        exited_ = true;
        done_cv_.notify_all();
    }

    template <class T>
    void ApplyState(Batch& b, const T& c) {
        Apply(b.bytes.data() + c.data, c.size);
        if (c.vs >= 0) state_.vs = std::move(b.vs[size_t(c.vs)]);
        if (c.ps >= 0) state_.ps = std::move(b.ps[size_t(c.ps)]);
    }

    void Execute(Batch& b, const Cmd& c) {
        const uint8_t* data = b.bytes.data() + c.data;
        switch (c.op) {
            case Op::DrawRun:
                for (uint32_t i = c.a; i < c.a + c.b; ++i) {
                    const DrawRecord& draw = b.draws[i];
                    ApplyState(b, draw);
                    const uint8_t* indices = draw.indices == UINT32_MAX ? nullptr : b.bytes.data() + draw.indices;
                    inner_->Draw(state_, draw.prim, draw.start, draw.count, indices);
                }
                break;
            case Op::State: ApplyState(b, c); break;
            case Op::Draw: inner_->Draw(state_, c.a, c.b, c.c, c.d ? data : nullptr); break;
            case Op::Clear: inner_->Clear(state_, c.a, c.size ? data : nullptr, c.b, c.c, c.f, c.d); break;
            case Op::Copy: inner_->Copy(c.s1, c.s2, c.a, c.b, c.c, 1.0f, 1.0f); break;
            case Op::Present:
                inner_->Present(c.s1);
                presents_run_++;
                break;
            case Op::Sync: inner_->Sync(c.a, 0); break;
            case Op::RecordLate: inner_->RecordLate(c.a); break;
            case Op::Flush: inner_->Flush(); break;
            case Op::Gamma: inner_->SetGamma(data); break;
            case Op::ClearReport: inner_->ClearReport(); break;
            case Op::GetReport: inner_->GetReport(c.a); break;
        }
    }

    // a State command's records; without the raw capture all are plain copies
    void Apply(const uint8_t* data, uint32_t size) {
        uint8_t* s = reinterpret_cast<uint8_t*>(&state_);
        bool verified = false, differs = false;
        for (const uint8_t* p = data; p < data + size;) {
            uint32_t head[2];
            std::memcpy(head, p, 8);
            const uint32_t kind = head[0] & kKind, off = head[0] & ~kKind, n = head[1];
            const uint8_t* from = p + 8;
            p += 8 + n;
            if (kind == kHeaders) {
                ApplyHeaders(from);
                continue;
            }
            if (kind == kChecked && !Same(s + off, from, n)) {
                size_t bytes = 0;
                for (size_t i = 0; i < n; i++) bytes += s[off + i] != from[i];
                if (off == ranges_[const_range_].off)
                    LOG_FIRST(4, "render thread: constants written without MarkConstants (%zu bytes)", bytes);
                else
                    LOG_FIRST(4, "render thread: state written without MarkState (%zu bytes, range at %u)", bytes, off);
            }
            if (kind == kVerified) {
                verified = true;
                if (!Same(s + off, from, n)) {
                    differs = true;
                    size_t i = 0;
                    while (s[off + i] == from[i]) i++;
                    LOG_FIRST(16, "render thread: state check: byte %zu of State differs (range at %u), capture %llu",
                              off + i, off, (unsigned long long)verified_.load() + 1);
                }
            }
            // a check's bytes too: the draw is drawn right, and one miss is counted once
            std::memcpy(s + off, from, n);
        }
        if (verified) {
            verified_++;
            if (differs) mismatches_++;
        }
    }

    // the render thread's half of Header: each header named, put in the render thread's ring where it changed
    void ApplyHeaders(const uint8_t* p) {
        uint8_t* s = reinterpret_cast<uint8_t*>(&state_);
        uint32_t mask;
        std::memcpy(&mask, p, 4);
        p += 4;
#if defined(__SWITCH__) && CT_PACK_BINDINGS
        UnpackBindings(state_, p);
        p += sizeof(PackedBindings);
#endif
        for (; mask; mask &= mask - 1, p += kSlotBytes) {
            uint32_t header;
            std::memcpy(&header, p, 4);
            uint32_t at = Resolve(header, p + 4);
            std::memcpy(s + slot_off_[__builtin_ctz(mask)], &at, 4);
        }
    }
    uint32_t Resolve(uint32_t header, const uint8_t* now) {
        Resource& c = render_resources_.Get(header);
        const uint64_t pos = render_ring_pos_;
        const bool made = !(c.made && SameHeader(c.bytes, now) && render_ring_pos_ - c.made < kHeaderRing / 2);
        if (made) {
            c.at = RingCopy(render_ring_, render_ring_pos_, now, kHeaderBytes);
            c.made = render_ring_pos_;
            std::memcpy(c.bytes, now, kHeaderBytes);
            if (stats_) render_copies_.store(render_copies_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        }
        if (verify_) CheckHeader(render_check_headers_, header, now, c.at, made, pos, render_ring_pos_);
        return c.at;
    }

    std::unique_ptr<Backend> inner_;
    std::vector<Range> ranges_;
    std::vector<Range> fixed_;

    // the title's thread
    std::unordered_map<uint32_t, HeaderCopy> headers_;
    // the last few lookups, in front of the maps (their elements stay put)
    template <typename T>
    struct Recent {
        uint32_t key = 0;
        T* value = nullptr;
    };
    std::array<Recent<HeaderCopy>, 64> recent_headers_{};
    std::array<Recent<uint64_t>, 64> recent_uses_{};
    Resources resources_;  // headers_ and last_use_ in one table, unless the capture is by range
    // CT_VERIFY_STATE: what the maps would have held, against the table
    std::unordered_map<uint32_t, HeaderCopy> check_headers_;
    std::unordered_map<uint32_t, uint64_t> check_use_;
    std::atomic<uint64_t> resources_checked_{0}, resource_mismatches_{0};
    uint64_t header_lookups_ = 0, submits_ = 0, wakes_ = 0, captured_ = 0;
    uint32_t ring_ = 0;
    uint64_t ring_pos_ = 0;
    Batch* cur_ = nullptr;
    State sent_;  // the state as the render thread will have it
    std::unordered_map<uint32_t, uint64_t> last_use_;
    std::unordered_set<uint32_t> written_;  // surfaces drawn since their last read-back, by data address
    uint32_t last_written_ = ~0u;           // the physical address Written last put in written_
    std::unordered_set<uint64_t> logged_;   // perf diagnostic: read-backs named once, by address and kind
    uint64_t next_id_ = 0;
    uint64_t presents_ = 0, draws_ = 0, draw_ns_ = 0, state_ns_ = 0, header_copies_ = 0, index_bytes_ = 0, compared_ = 0,
             state_bytes_ = 0;  // capture diagnostics
    uint64_t last_present_ = 0;
    uint64_t capture_ns_ = 0;  // this frame's recording time so far, published to g_perf_capture_ns at Present

    // the render thread
    State state_;
    // the raw capture: the header copies (Resolve), in a ring of their own, and CT_VERIFY_STATE's maps of them
    uint32_t render_ring_ = 0;
    uint64_t render_ring_pos_ = 0;
    Resources render_resources_;
    std::unordered_map<uint32_t, HeaderCopy> render_check_headers_;
    uint32_t slot_off_[kSlots] = {};  // where in State each header goes, in SendResources' order
    std::atomic<uint64_t> render_copies_{0};  // header copies made, for CT_PERF_DIAG
    uint64_t render_copies_seen_ = 0;          // the title's thread: render_copies_ at the last log

    std::mutex m_;
    std::condition_variable cv_;
    std::condition_variable done_cv_;
    std::deque<Batch*> queue_;
    std::vector<Batch*> free_;
    std::atomic<uint64_t> done_{0};
    std::atomic<uint64_t> presents_run_{0};                // presents the render thread ran
    std::unique_ptr<std::atomic<uint64_t>[]> batch_frame_{new std::atomic<uint64_t>[kFrameRing]()};
    bool stop_ = false;
    bool exited_ = false;
    bool park_ = false, parked_ = false;
    bool sleeping_ = false;  // the render thread waits on cv_
};

}  // namespace

// the clean exit (switch/headless/clean_exit.cpp), before it pauses every thread: a thread paused inside the
// renderer would leave its locks held for the device's destruction
bool ParkRenderThread() { return !g_threaded || g_threaded->Park(std::chrono::milliseconds(500)); }

std::unique_ptr<Backend> CreateThreadedBackend(std::unique_ptr<Backend> inner) {
    return std::make_unique<Threaded>(std::move(inner));
}

}  // namespace gpu
