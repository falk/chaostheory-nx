// Diagnostic-only array-search counts. No code or branches in normal builds.
#pragma once
#ifdef CT_PROFILE_SEARCHES
#include <array>
#include <mutex>
#include <vector>

#include "core/log.h"

namespace hot {
struct SearchCounts {
    uint32_t function = 0, caller = 0, max = 0;
    uint64_t calls = 0, hits = 0, slots = 0, lengths = 0;
    std::array<uint64_t, 8> bins{}; // 0, 1..4, 5..16, 17..64, 65..256, 257..1024, 1025..4096, larger
};

inline void RecordSearch(uint32_t function, uint32_t caller, int32_t count, uint32_t result) {
    struct State {
        std::mutex mutex;
        std::array<SearchCounts, 128> rows{};
        size_t used = 0;
        uint64_t calls = 0, dropped = 0;
    };
    static State state;
    std::vector<SearchCounts> snapshot;
    uint64_t calls = 0, dropped = 0;
    {
        std::lock_guard lock(state.mutex);
        ++state.calls;
        size_t i = 0;
        while (i < state.used && (state.rows[i].function != function || state.rows[i].caller != caller)) ++i;
        if (i == state.rows.size()) ++state.dropped;
        else {
            if (i == state.used) { ++state.used; state.rows[i].function = function; state.rows[i].caller = caller; }
            auto& r = state.rows[i];
            const uint32_t n = count > 0 ? uint32_t(count) : 0;
            const bool hit = result < n;
            ++r.calls; r.hits += hit; r.slots += hit ? result + 1 : n; r.lengths += n;
            if (n > r.max) r.max = n;
            const unsigned bin = n == 0 ? 0 : n <= 4 ? 1 : n <= 16 ? 2 : n <= 64 ? 3 :
                                 n <= 256 ? 4 : n <= 1024 ? 5 : n <= 4096 ? 6 : 7;
            ++r.bins[bin];
        }
        if (state.calls % 4096 == 0) {
            snapshot.assign(state.rows.begin(), state.rows.begin() + state.used);
            calls = state.calls; dropped = state.dropped;
        }
    }
    if (snapshot.empty()) return;
    LOGR("search-profile: begin snapshot=%llu dropped=%llu rows=%zu", (unsigned long long)calls,
         (unsigned long long)dropped, snapshot.size());
    for (const auto& r : snapshot)
        LOGR("search-profile: row snapshot=%llu function=%08X caller=%08X calls=%llu hits=%llu lengths=%llu slots=%llu max=%u bins=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
             (unsigned long long)calls, r.function, r.caller, (unsigned long long)r.calls, (unsigned long long)r.hits,
             (unsigned long long)r.lengths, (unsigned long long)r.slots, r.max,
             (unsigned long long)r.bins[0], (unsigned long long)r.bins[1], (unsigned long long)r.bins[2],
             (unsigned long long)r.bins[3], (unsigned long long)r.bins[4], (unsigned long long)r.bins[5],
             (unsigned long long)r.bins[6], (unsigned long long)r.bins[7]);
    LOGR("search-profile: end snapshot=%llu", (unsigned long long)calls);
}
} // namespace hot
#endif
