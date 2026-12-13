#pragma once

#include <cstdlib>
#include <cstring>

namespace perfstats {

// Read after launch arguments have been installed. Existing diagnostic runs
// still request their counters, including dedicated ROI measurement builds.
inline bool Enabled() {
#if !defined(__SWITCH__) || defined(CT_ROI_BUILD) || defined(CT_RENDER_DIAGNOSTICS)
    return true;
#else
    static const bool enabled = [] {
        auto on = [](const char* key) {
            const char* value = std::getenv(key);
            return value && std::strcmp(value, "1") == 0;
        };
        return on("XBE_PERF_STATS") || on("CT_PERF_DIAG") || on("CT_RENDER_DIAG") || on("CT_CPU_DIAG");
    }();
    return enabled;
#endif
}

}  // namespace perfstats
