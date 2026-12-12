#pragma once
#include <cstdint>

namespace ctdiag {

struct CpuSample {
    uint64_t identity = 0, wall = 0, cpu = 0, frames = 0, uncertainty = 0;
    bool valid = false;
};

struct CpuDelta {
    uint64_t wall = 0, cpu = 0, frames = 0;
    bool valid = false;
};

// Pair each thread's CPU counter with its own query midpoint and frame count.
// Failed queries, handle changes and counter resets must not bridge intervals.
class CpuInterval {
public:
    CpuDelta Take(CpuSample now) {
        CpuDelta delta;
        if (now.valid && previous_.valid && now.identity == previous_.identity &&
            now.wall > previous_.wall && now.cpu >= previous_.cpu && now.frames > previous_.frames) {
            delta = {now.wall - previous_.wall, now.cpu - previous_.cpu, now.frames - previous_.frames, true};
            // A single thread cannot run longer than elapsed wall time. Query
            // latency bounds allow for the two midpoint measurements' error.
            if (delta.cpu > delta.wall && delta.cpu - delta.wall > now.uncertainty + previous_.uncertainty)
                delta.valid = false;
        }
        previous_ = now.valid ? now : CpuSample{};
        return delta;
    }

private:
    CpuSample previous_;
};

} // namespace ctdiag
