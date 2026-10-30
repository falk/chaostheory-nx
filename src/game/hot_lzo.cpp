// Native form of sc3.xbe's LZO1X decompressor (miniLZO's lzo1x_decompress, the unchecked form, with its x86 copies of
// four bytes at a time), which the game runs on its compressed data blocks each time the block in use changes
// (sub_001A1D36, into the buffer at 0x5D73BC), near the top of a mission profile. The stream is walked as the
// original walks it: every literal run and match copies the same bytes in the same order (a match nearer than four
// bytes byte by byte, as the original does; runs that cannot overlap in one memcpy), and the guest is left as the
// original leaves it: the out length, the result (0, or -4 / -8 when the stream ends before / after its input),
// ecx, edx, the pushed registers and the input end written over the first argument (CT_VERIFY_HOT compares every
// call, the output bytes through the length a pass without writes finds first).
//   sub_00258C9D  cdecl (src, src_len, dst, &dst_len, wrkmem): lzo1x_decompress
#ifdef CT_IMAGE_SC3
#include "game/hot_paths.h"
#include "game/hot_verify.h"

#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "core/log.h"

X86_EXTERN_FUNC(__imp__sub_00258C9D);
#ifdef CT_VERIFY_HOT
#include "kernel/memory.h"
X86_EXTERN_FUNC(__imp__sub_00259D91);
#endif

namespace {

// n bytes from s to d as the original's loops copy them: forward, the bytes a copy writes visible to its later reads
inline void Forward(uint8_t* d, const uint8_t* s, uint32_t n) {
    if (d >= s + n || s >= d + n) {
        std::memcpy(d, s, n);
        return;
    }
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
}

// four bytes at a time while the distance is four or more: the same bytes as a forward copy
inline void Forward4(uint8_t* d, const uint8_t* s, uint32_t n) {
    if (d >= s + n || s >= d + n) {
        std::memcpy(d, s, n);
        return;
    }
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t w;
        std::memcpy(&w, s + i, 4);
        std::memcpy(d + i, &w, 4);
    }
    for (; i < n; i++) d[i] = s[i];
}

struct End {
    uint32_t ip, op;
    uint32_t low;  // kWrite: the lowest byte a match read
};

// the stream at src into dst; kWrite false: only the control flow (it depends on the input bytes alone), for the
// output length
template <bool kWrite>
End Decompress(uint8_t* base, uint32_t src, uint32_t dst) {
    const uint8_t* ip = X86_PTR(const uint8_t, src);
    uint8_t* op = X86_PTR(uint8_t, dst);
    uint32_t t;
    const uint8_t* m;
    const uint8_t* low = op;
    auto lit = [&](uint32_t n, bool words) {  // a literal run: four bytes at a time (words) or byte by byte
        if (kWrite) {
            if (words) Forward4(op, ip, n);
            else Forward(op, ip, n);
        }
        op += n;
        ip += n;
    };
    auto copy = [&](uint32_t n) {  // a match of n bytes from m
        if (kWrite) {
            if (m < low) low = m;
            if (n >= 6 && op - m >= 4) Forward4(op, m, n);
            else Forward(op, m, n);
        }
        op += n;
    };
    if (*ip > 17) {
        t = *ip++ - 17u;
        if (t < 4) goto match_next;
        lit(t, false);
        goto first_literal_run;
    }
    for (;;) {
        t = *ip++;
        if (t >= 16) goto match;
        if (t == 0) {
            while (*ip == 0) {
                t += 255;
                ip++;
            }
            t += 15u + *ip++;
        }
        lit(t + 3, true);
    first_literal_run:
        t = *ip++;
        if (t >= 16) goto match;
        m = op - 0x801 - (t >> 2) - (uint32_t(ip[0]) << 2);
        ip++;
        copy(3);
        goto match_done;
        for (;;) {
        match:
            if (t >= 64) {
                m = op - 1 - ((t >> 2) & 7) - (uint32_t(ip[0]) << 3);
                ip++;
                t = (t >> 5) - 1;
                copy(t + 2);
                goto match_done;
            } else if (t >= 32) {
                t &= 31;
                if (t == 0) {
                    while (*ip == 0) {
                        t += 255;
                        ip++;
                    }
                    t += 31u + *ip++;
                }
                m = op - 1 - ((ip[0] | uint32_t(ip[1]) << 8) >> 2);
                ip += 2;
            } else if (t >= 16) {
                m = op - ((t & 8) << 11);
                t &= 7;
                if (t == 0) {
                    while (*ip == 0) {
                        t += 255;
                        ip++;
                    }
                    t += 7u + *ip++;
                }
                m -= (ip[0] | uint32_t(ip[1]) << 8) >> 2;
                ip += 2;
                if (m == op) goto eof;
                m -= 0x4000;
            } else {
                m = op - 1 - (t >> 2) - (uint32_t(ip[0]) << 2);
                ip++;
                copy(2);
                goto match_done;
            }
            copy(t + 2);
        match_done:
            t = ip[-2] & 3u;
            if (t == 0) break;
        match_next:
            lit(t, false);
            t = *ip++;
        }
    }
eof:
    return {uint32_t(ip - base), uint32_t(op - base), uint32_t(low - base)};
}

// The game keeps one block at a time (sub_001A1D36 decompresses again whenever another object's block is wanted), so
// objects drawn in turn decompress the same streams every frame, hundreds a second where many take turns. A stream's
// output depends on the bytes it read alone when its matches stay inside its own output and its input and output do
// not overlap: such a stream's output is kept, and a later call whose input is the same bytes copies it.
struct Kept {
    uint32_t read = 0, wrote = 0;
    std::vector<uint8_t> in, out;
};
// every block of a level fits: emptied whole in the rare case it would grow past this
constexpr size_t kKeptBytes = 64u << 20;
constexpr uint32_t kKeepMax = 256u << 10;
std::mutex g_kept_lock;
std::unordered_map<uint32_t, Kept> g_kept;  // by the stream's address
size_t g_kept_bytes = 0;
uint64_t g_calls = 0, g_hits = 0, g_misses = 0;

// CT_PERF_DIAG=1: the kept blocks' hits logged
bool PerfDiag() {
    static const bool on = [] {
        const char* e = std::getenv("CT_PERF_DIAG");
        return e && *e == '1';
    }();
    return on;
}

bool Apart(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) { return a + an <= b || b + bn <= a; }

End Cached(uint8_t* base, uint32_t src, uint32_t dst) {
    std::lock_guard<std::mutex> lock(g_kept_lock);
    const uint64_t n = ++g_calls;
    if (PerfDiag() && !(n & (n - 1)))
        LOGI("perf: lzo blocks, %llu calls: %llu copied from kept output, %llu decompressed, %zu kept (%zu KB)",
             (unsigned long long)n, (unsigned long long)g_hits, (unsigned long long)g_misses, g_kept.size(),
             g_kept_bytes >> 10);
    if (auto it = g_kept.find(src); it != g_kept.end()) {
        const Kept& k = it->second;
        if (Apart(src, k.read, dst, k.wrote) && !std::memcmp(X86_PTR(uint8_t, src), k.in.data(), k.read)) {
            std::memcpy(X86_PTR(uint8_t, dst), k.out.data(), k.wrote);
            g_hits++;
            return {src + k.read, dst + k.wrote, dst};
        }
    }
    g_misses++;
    const End end = Decompress<true>(base, src, dst);
    const uint32_t read = end.ip - src, wrote = end.op - dst;
    if (end.ip > src && end.low >= dst && read <= kKeepMax && wrote <= kKeepMax && Apart(src, read, dst, wrote)) {
        Kept& k = g_kept[src];
        g_kept_bytes -= k.in.size() + k.out.size();
        if (g_kept_bytes + read + wrote > kKeptBytes) {
            g_kept.clear();
            g_kept_bytes = 0;
        }
        Kept& slot = g_kept[src];
        slot.read = read;
        slot.wrote = wrote;
        slot.in.assign(X86_PTR(uint8_t, src), X86_PTR(uint8_t, src) + read);
        slot.out.assign(X86_PTR(uint8_t, dst), X86_PTR(uint8_t, dst) + wrote);
        g_kept_bytes += read + wrote;
    }
    return end;
}

void Lzo(X86Context& ctx, uint8_t* base) {
    const uint32_t e = ctx.esp, src = X86_MEM32(e + 4), len = X86_MEM32(e + 8), dst = X86_MEM32(e + 12),
                   out_len = X86_MEM32(e + 16), in_end = src + len;
    X86_MEM32(e - 4) = ctx.ebp;
    X86_MEM32(e - 8) = ctx.ebx;
    X86_MEM32(e - 12) = ctx.esi;
    X86_MEM32(e + 4) = in_end;
    X86_MEM32(out_len) = 0;
    X86_MEM32(e - 16) = ctx.edi;
    X86_MEM32(e - 20) = 4;
    const End end = Cached(base, src, dst);
    X86_MEM32(out_len) = end.op - dst;
    const uint32_t ecx = end.ip < in_end ? 0xFFFFFFF8u : 0xFFFFFFFCu;
    ctx.ecx = ecx;
    ctx.eax = end.ip == in_end ? 0 : ecx;
    ctx.edx = out_len;
    ctx.esp = e + 4;
}

}  // namespace

X86_FUNC(sub_00258C9D) {
#ifndef CT_VERIFY_HOT
    Lzo(ctx, base);
#else
    static std::atomic<uint64_t> calls{0}, bad{0};
    // plain uint32_t locals: devkitA64's GCC 16 fails on arguments of the unaligned load's type
    const uint32_t e = ctx.esp, src = X86_MEM32(e + 4), dst = X86_MEM32(e + 12), out_len = X86_MEM32(e + 16);
    const End end = Decompress<false>(base, src, dst);
    hot::Ranges ranges;
    ranges.Add(e - 0x40, 0x58);
    ranges.Add(out_len, 4);
    ranges.Add(dst, end.op - dst + 16);
    hot::VerifyAll("sub_00258C9D", ctx, base, Lzo, __imp__sub_00258C9D, ranges, calls, bad, nullptr);
    // rarer than the others: the count from the first call on
    if (const uint64_t c = calls.load(); (c & (c - 1)) == 0 && c < 1024)
        LOGI("verify sub_00258C9D: %llu calls, %llu mismatches (this one %u bytes)", (unsigned long long)c,
             (unsigned long long)bad.load(), end.op - dst);
#endif
}

#ifdef CT_VERIFY_HOT
// A mission run under Ryubing may not change blocks at all: every stream the game compresses (lzo1x_999_compress,
// cdecl (src, src_len, dst, &dst_len, wrkmem); the profile and save data at the start) is also decompressed by both
// forms, a synthetic call in the dead stack below esp into a buffer of its own, compared as a real call is and
// checked against the bytes compressed.
X86_FUNC(sub_00259D91) {
    const uint32_t e = ctx.esp, src = X86_MEM32(e + 4), src_len = X86_MEM32(e + 8), comp = X86_MEM32(e + 12),
                   comp_len_at = X86_MEM32(e + 16);
    __imp__sub_00259D91(ctx, base);
    if (ctx.eax != 0 || src_len > (64u << 20)) return;
    static uint32_t out = 0, room = 0;
    if (room < src_len + 64) {
        room = src_len + 64 + (1u << 16);
        out = mem::AllocSystem(room);
    }
    static std::atomic<uint64_t> calls{0}, bad{0}, wrong{0};
    X86Context c;
    const uint32_t lo = (ctx.esp - 0x400) & ~15u, sp = lo + 0x100;  // the call's frame, its out length at lo + 0x180
    std::vector<uint8_t> keep(X86_PTR(uint8_t, lo), X86_PTR(uint8_t, lo) + 0x200);
    const End end = Decompress<false>(base, comp, out);
    hot::Ranges ranges;
    ranges.Add(lo, 0x200);
    ranges.Add(out, end.op - out + 16);
    // twice: the second call copies the output the first one kept
    for (int pass = 0; pass < 2; pass++) {
        c = ctx;
        c.esp = sp;
        X86_MEM32(sp) = 0x259DAFu;
        X86_MEM32(sp + 4) = comp;
        X86_MEM32(sp + 8) = X86_MEM32(comp_len_at);
        X86_MEM32(sp + 12) = out;
        X86_MEM32(sp + 16) = lo + 0x180;
        X86_MEM32(sp + 20) = 0;
        std::memset(X86_PTR(uint8_t, out), 0xCD, end.op - out + 16);
        hot::VerifyAll("sub_00258C9D", c, base, Lzo, __imp__sub_00258C9D, ranges, calls, bad, nullptr);
        if (c.eax != 0 || X86_MEM32(lo + 0x180) != src_len ||
            std::memcmp(X86_PTR(uint8_t, out), X86_PTR(uint8_t, src), src_len))
            ++wrong;
    }
    std::memcpy(X86_PTR(uint8_t, lo), keep.data(), keep.size());
    const uint32_t comp_len = X86_MEM32(comp_len_at);
    if (const uint64_t k = calls.load(); (k & (k - 1)) == 0)
        LOGI("verify sub_00258C9D: %llu compressed streams decompressed, %llu mismatches, %llu not the bytes "
             "compressed (this one %u to %u bytes)", (unsigned long long)k, (unsigned long long)bad.load(),
             (unsigned long long)wrong.load(), comp_len, src_len);
}
#endif
#endif  // CT_IMAGE_SC3
