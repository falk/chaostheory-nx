// Embedded in the optional sc3 hot partition by pass_esp.py. The engine
// stores the box and sphere in world space and uses row-vector matrices.
#include <cstdint>
#include <cstring>

static inline bool OutsideMeshView(const uint8_t* object, const uint8_t* view) {
    float projection[16];
    std::memcpy(projection, view + 0x8c, sizeof projection);
    if (!(projection[0] > 0 && projection[5] > 0 && projection[11] == 1 && projection[15] == 0)) return false;

    float lo[3], hi[3], sphere[4], m[16];
    std::memcpy(lo, object + 0x4c, sizeof lo);
    std::memcpy(hi, object + 0x58, sizeof hi);
    std::memcpy(sphere, object + 0x68, sizeof sphere);
    std::memcpy(m, view + 0x10c, sizeof m);
    if (!(sphere[3] > 0 && sphere[3] < 100000)) return false;
    for (int i = 0; i < 3; ++i) {
        if (!(lo[i] <= sphere[i] && sphere[i] <= hi[i] && lo[i] >= -1e6f && hi[i] <= 1e6f)) return false;
    }

    // Test W +/- X and W +/- Y only. Both bounds must be completely
    // outside the same plane. Leave three clip units of slack at the edge.
    for (int k = 0; k < 4; ++k) {
        int j = k & 1;
        float sign = k < 2 ? 1.f : -1.f;
        float x = m[3] + sign * m[j], y = m[7] + sign * m[4 + j];
        float z = m[11] + sign * m[8 + j], w = m[15] + sign * m[12 + j];
        float normal2 = x * x + y * y + z * z;
        if (!(normal2 > 0 && normal2 < 10000 && w >= -1e7f && w <= 1e7f)) continue;
        float t = x * sphere[0] + y * sphere[1] + z * sphere[2] + w + 3;
        if (!(t < 0 && t * t > sphere[3] * sphere[3] * normal2)) continue;
        float edge = x * (x >= 0 ? hi[0] : lo[0]) + y * (y >= 0 ? hi[1] : lo[1]) +
                     z * (z >= 0 ? hi[2] : lo[2]) + w;
        if (edge < -3) return true;
    }
    return false;
}
