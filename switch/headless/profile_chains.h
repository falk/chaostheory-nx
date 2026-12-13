#pragma once

#include <algorithm>
#include <charconv>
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

    // Sort references only. Adjacent stacks usually share almost all callers.
    // Stream hexadecimal keep,count,suffix...; records across numbered lines.
    template<class Emit>
    void Write(Emit emit) const {
        std::vector<const decltype(paths)::value_type*> rows;
        rows.reserve(paths.size());
        for (const auto& row : paths) rows.push_back(&row);
        std::sort(rows.begin(), rows.end(), [](auto a, auto b) { return a->first < b->first; });

        unsigned seq = 0;
        char line[448];
        char* at = line;
        auto flush = [&] {
            *at = 0;
            emit(seq++, line);
            at = line;
        };
        auto word = [&](uint64_t value, char delimiter) {
            if (at > line + sizeof(line) - 18) flush();
            at = std::to_chars(at, line + sizeof(line), value, 16).ptr;
            *at++ = delimiter;
        };
        const std::vector<uint32_t>* prev = nullptr;
        for (auto row : rows) {
            const auto& path = row->first;
            size_t keep = 0;
            while (prev && keep < prev->size() && keep < path.size() && (*prev)[keep] == path[keep]) ++keep;
            word(keep, ',');
            word(row->second, ',');
            for (size_t j = keep; j < path.size(); ++j) word(path[j], j + 1 == path.size() ? ';' : ',');
            prev = &path;
        }
        if (at != line) flush();
    }

    void Clear() { paths.clear(); accepted = dropped = 0; }

    std::vector<uint32_t> path;  // reuse scratch for recurring samples
    void Add(const uint32_t* leaf_first, size_t count) {
        path.clear();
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
