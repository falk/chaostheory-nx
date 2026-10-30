// The constant range of State (vsc, psc and the viewport, up to rt) in 64 byte pieces, a bit each: d3d8.cpp marks
// the pieces it writes, the render thread (render_thread.cpp) sends only those instead of comparing the 3.3 KB on
// every draw. A write that misses MarkConstants is found by the render thread's periodic full comparison.
// The rest of State likewise in 64 byte pieces from its start (MarkState): the capture copies the marked pieces of
// what it sends as they are, and the resource headers on every draw.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "gpu/state.h"

namespace gpu {

constexpr size_t kConstPiece = 64;
static_assert((offsetof(State, rt) - offsetof(State, vsc) + kConstPiece - 1) / kConstPiece <= 64);

extern std::atomic<uint64_t> g_const_dirty;

// A mark reads the word first and makes the atomic or only for bits not set yet: the A57 has no single instruction
// atomics (a load and store exclusive pair each), and between two draws the title marks the same pieces over and over
// (stage states, simple render states, the same constants). The capture (render_thread.cpp) takes them all at the
// next draw.
inline void SetBits(std::atomic<uint64_t>& w, uint64_t bits) {
    if ((w.load(std::memory_order_relaxed) & bits) == bits) return;
    w.fetch_or(bits, std::memory_order_relaxed);
}

// n bytes at p, inside s's constant range
inline void MarkConstants(const State& s, const void* p, size_t n) {
    if (!n) return;
    size_t off = size_t(static_cast<const uint8_t*>(p) - reinterpret_cast<const uint8_t*>(&s.vsc));
    size_t first = off / kConstPiece, last = (off + n - 1) / kConstPiece;
    uint64_t bits = (last >= 63 ? ~0ull : (2ull << last) - 1) & ~((1ull << first) - 1);
    SetBits(g_const_dirty, bits);
}

inline void MarkAllConstants() { g_const_dirty.store(~0ull, std::memory_order_relaxed); }

constexpr size_t kStatePiece = 64;
constexpr size_t kStateWords = (sizeof(State) + kStatePiece * 64 - 1) / (kStatePiece * 64);

extern std::atomic<uint64_t> g_state_dirty[kStateWords];

// n bytes at p, inside s (d3d8.cpp's State: offsets fold to constants)
inline void MarkState(const State& s, const void* p, size_t n) {
    if (!n) return;
    size_t off = size_t(static_cast<const uint8_t*>(p) - reinterpret_cast<const uint8_t*>(&s));
    size_t first = off / kStatePiece, last = (off + n - 1) / kStatePiece;
    for (size_t w = first / 64; w <= last / 64; w++) {
        size_t lo = w == first / 64 ? first % 64 : 0, hi = w == last / 64 ? last % 64 : 63;
        uint64_t bits = (hi == 63 ? ~0ull : (2ull << hi) - 1) & ~((1ull << lo) - 1);
        SetBits(g_state_dirty[w], bits);
    }
}
template <typename T>
inline void MarkField(const State& s, const T& field) { MarkState(s, &field, sizeof(field)); }

inline void MarkAllState() {
    for (auto& w : g_state_dirty) w.store(~0ull, std::memory_order_relaxed);
    MarkAllConstants();
}

}  // namespace gpu
