#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ct::profile {

// Sampled native symbol paths, not dynamic call counts. Adjacent duplicate
// symbols are collapsed (LR can name the current function again); recursive
// depth, inlining and tail calls therefore cannot be reconstructed exactly.
struct ChainHash {
    size_t operator()(const std::vector<uint32_t>& path) const {
        size_t h = 0;
        for (uint32_t pc : path) h = (h ^ pc) * size_t(0x100000001b3ull);
        return h;
    }
};

struct Chains {
    explicit Chains(size_t limit = 16384) : limit(limit) {}
    size_t limit;
    uint64_t accepted = 0, dropped = 0;
    std::unordered_map<std::vector<uint32_t>, uint64_t, ChainHash> paths;

    void Clear() { paths.clear(); accepted = dropped = 0; }

    void Add(const uint32_t* leaf_first, size_t count) {
        std::vector<uint32_t> path;
        path.reserve(count);
        for (size_t i = count; i; --i)
            if (path.empty() || path.back() != leaf_first[i - 1]) path.push_back(leaf_first[i - 1]);
        if (path.empty()) { ++dropped; return; }
        auto found = paths.find(path);
        if (found != paths.end()) ++found->second;
        else if (paths.size() < limit) paths.emplace(std::move(path), 1);
        else { ++dropped; return; }
        ++accepted;
    }
};

} // namespace ct::profile
