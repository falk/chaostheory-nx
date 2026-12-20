#include "mesh_cull.h"
#include <array>
#include <cassert>
#include <limits>
#include <random>

int main() {
    std::array<float, 30> object{};
    std::array<float, 83> view{};
    float* projection = view.data() + 35;
    float* matrix = view.data() + 67;
    projection[0] = projection[5] = projection[11] = 1;
    matrix[0] = matrix[5] = matrix[11] = 1;
    auto outside = [&] {
        return OutsideMeshView(reinterpret_cast<const uint8_t*>(object.data()),
                               reinterpret_cast<const uint8_t*>(view.data()));
    };
    auto place = [&](float x, float y, float z, float size, float radius) {
        float center[] = {x, y, z};
        for (int i = 0; i < 3; ++i) {
            object[19 + i] = center[i] - size;
            object[22 + i] = center[i] + size;
            object[26 + i] = center[i];
        }
        object[29] = radius;
    };
    for (float sign : {-1.f, 1.f}) {
        place(16 * sign, 0, 10, 1, 2);
        assert(outside());
        place(0, 16 * sign, 10, 1, 2);
        assert(outside());
        place(15 * sign, 0, 10, 1, 1);
        assert(!outside());  // box touches the margin
        place(16 * sign, 0, 10, 1, 3);
        assert(!outside());  // sphere overlaps
    }
    place(100, 0, 10, 1, 2);
    projection[15] = 1;
    assert(!outside());
    projection[15] = 0;
    object[29] = std::numeric_limits<float>::quiet_NaN();
    assert(!outside());
    object[29] = 2;
    object[19] = 105;
    assert(!outside());

    std::mt19937 rng(720);
    std::uniform_real_distribution<float> coord(-100, 100), coeff(-2, 2), extent(0.1f, 20);
    unsigned rejected = 0;
    for (int i = 0; i < 20000; ++i) {
        place(coord(rng), coord(rng), coord(rng), extent(rng), extent(rng));
        for (int k = 0; k < 16; ++k) matrix[k] = coeff(rng);
        if (!outside()) continue;
        ++rejected;
        // A common outside plane must exclude all eight corners and the sphere.
        bool valid = false;
        for (int j : {0, 1}) for (double sign : {-1., 1.}) {
            double n[4];
            for (int k = 0; k < 4; ++k) n[k] = matrix[4*k+3] + sign * matrix[4*k+j];
            double t = n[3], norm2 = 0;
            for (int k = 0; k < 3; ++k) {
                t += n[k] * object[26+k];
                norm2 += n[k] * n[k];
            }
            if (t >= 0 || t*t <= norm2 * object[29] * object[29]) continue;
            bool clear = true;
            for (int mask = 0; mask < 8; ++mask) {
                double d = n[3];
                for (int k = 0; k < 3; ++k) d += n[k] * object[((mask >> k) & 1 ? 22 : 19) + k];
                if (d >= 0) clear = false;
            }
            valid |= clear;
        }
        assert(valid);
    }
    assert(rejected > 1000 && rejected < 20000);
}
