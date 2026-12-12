#include "../headless/profile_chains.h"
#include <cassert>
#include <cstdio>

int main() {
    ct::profile::Chains c(2);
    const uint32_t path[] = {1, 1, 2, 3};
    c.Add(path, 4);
    c.Add(path, 4);
    assert(c.paths.at({3, 2, 1}) == 2);
    const uint32_t gap[] = {1, 0xffffffff, 3};
    c.Add(gap, 3);
    assert(c.paths.at({3, 0xffffffff, 1}) == 1); // never join through an unknown frame
    const uint32_t third[] = {4, 3};
    c.Add(third, 2);
    assert(c.paths.size() == 2 && c.dropped == 1);
    c.Add(path, 4); // existing paths still counted after capacity is reached
    c.Add(path, 0);
    assert(c.accepted == 4 && c.dropped == 2);
    uint64_t total = 0;
    for (auto& [key, count] : c.paths) total += count;
    assert(total == c.accepted);
    c.Clear();
    c.Add(third, 2);
    assert(c.accepted == 1 && c.dropped == 0 && c.paths.size() == 1);
    std::puts("chain direction, duplicate normalization, unknown gaps, capacity and accounting passed");
}
