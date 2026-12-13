#pragma once
#include <cstdint>
#include <cstdio>
#include <vector>
#include <zlib.h>

namespace ct::profile {

struct Sym {
    uint32_t start, name_offset;
};
static_assert(sizeof(Sym) == 8);

// Read the original SD table or two independently compressed RomFS blocks.
// Keep offsets in memory so the address search touches half as many bytes.
inline bool ReadSymbols(FILE* f, uint32_t anchor, std::vector<Sym>& syms, std::vector<char>& names) {
    uint32_t hdr[3];
    if (std::fread(hdr, 4, 3, f) != 3 || hdr[2] != anchor || !hdr[1] || hdr[1] > (1u << 20)) return false;
    bool packed = hdr[0] == 0x4D59535Au;  // ZSYM
    const uint32_t pair_bytes = hdr[1] * sizeof(Sym);
    uint32_t name_bytes;
    if (packed) {
        if (std::fread(&name_bytes, 4, 1, f) != 1) return false;
    } else {
        if (hdr[0] != 0x4D595342u || std::fseek(f, 0, SEEK_END)) return false;
        long end = std::ftell(f);
        if (end <= long(sizeof(hdr) + pair_bytes) || end > (1L << 26) || std::fseek(f, sizeof(hdr), SEEK_SET))
            return false;
        name_bytes = end - sizeof(hdr) - pair_bytes;
    }
    if (!name_bytes || name_bytes > (1u << 25)) return false;
    auto read = [&](void* dest, uint32_t bytes) {
        if (!packed) return std::fread(dest, 1, bytes, f) == bytes;
        uint32_t size;
        if (std::fread(&size, 4, 1, f) != 1 || size > compressBound(bytes)) return false;
        std::vector<uint8_t> buf(size);
        uLongf len = bytes;
        return std::fread(buf.data(), 1, size, f) == size &&
               uncompress(static_cast<Bytef*>(dest), &len, buf.data(), size) == Z_OK && len == bytes;
    };
    syms.resize(hdr[1]);
    if (!read(syms.data(), pair_bytes)) return false;
    names.resize(name_bytes);
    if (!read(names.data(), name_bytes) || names.back()) return false;
    for (size_t i = 0; i < syms.size(); ++i)
        if (syms[i].name_offset >= name_bytes || (i && syms[i].start <= syms[i - 1].start)) return false;
    return true;
}
} // namespace ct::profile
