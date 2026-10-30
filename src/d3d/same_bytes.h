// Equal bytes, 16 at a time: the D3D layer (d3d8.cpp's state syncs, about 530 bytes a draw) and the render thread's
// capture (render_thread.cpp) compare state on every draw, where memcmp's call and byte tail made a part of the cost.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#ifdef __SWITCH__
#include <arm_neon.h>
#else
#include <smmintrin.h>
#endif

namespace d3d {

inline bool SameBytes(const void* x, const void* y, size_t n) {
    const uint8_t* a = static_cast<const uint8_t*>(x);
    const uint8_t* b = static_cast<const uint8_t*>(y);
    size_t i = 0;
#ifdef __SWITCH__
    uint8x16_t diff = vdupq_n_u8(0);
    for (; i + 16 <= n; i += 16) diff = vorrq_u8(diff, veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
    if (vmaxvq_u32(vreinterpretq_u32_u8(diff))) return false;
#else
    __m128i diff = _mm_setzero_si128();
    for (; i + 16 <= n; i += 16)
        diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i)),
                                                _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i))));
    if (!_mm_testz_si128(diff, diff)) return false;
#endif
    return i == n || !std::memcmp(a + i, b + i, n - i);
}

}  // namespace d3d
