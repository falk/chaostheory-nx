// sc3.xbe's zlib (1.1.3, linked in) by the host's: the saves are deflated by the save thread, which the translated
// deflate keeps busy for many seconds at a mission's first autosave. Both are cdecl and leave the caller's stack
// as it was; any valid deflate stream inflates the same, so the host's output (a newer zlib) reads back anywhere.
// The save is a run of 16 KB blocks, each deflated on its own into a 20000 byte buffer; the title asks for zlib's
// default level, whose lazy matching is most of a mission start autosave's 0.4 s of deflate on the console. Level 1
// deflates the same blocks about twice as fast, 9% larger (Lighthouse: 3.23 MB to 1.14 MB instead of 1.04 MB, in a
// save slot of 2.5 MB; the largest block 13 KB of the 20000 bytes); a block level 1 cannot fit goes at the title's.
//   sub_00024FAA  compress2(dest, &destLen, src, srcLen, level)
//   sub_00029371  uncompress(dest, &destLen, src, srcLen)
#ifdef CT_IMAGE_SC3
#include <zlib.h>

#include "core/log.h"
#include "cpu/x86_ops.h"

namespace {

uint32_t Arg(X86Context& ctx, uint8_t* base, int i) { return X86_MEM32(ctx.esp + 4 + 4 * uint32_t(i)); }

constexpr int kSaveLevel = 1;  // the level the saves are deflated at

}  // namespace

X86_FUNC(sub_00024FAA) {
    const uint32_t dest = Arg(ctx, base, 0), len_at = Arg(ctx, base, 1), src = Arg(ctx, base, 2),
                   src_len = Arg(ctx, base, 3);
    const int asked = int32_t(Arg(ctx, base, 4));
    const int level = kSaveLevel;
    const uLongf room = X86_MEM32(len_at);
    uLongf len = room;
    int rc = compress2(X86_PTR(Bytef, dest), &len, X86_PTR(Bytef, src), src_len, level);
    if (rc == Z_BUF_ERROR && level != asked) {  // a block the faster level could not fit: as the title asked
        len = room;
        rc = compress2(X86_PTR(Bytef, dest), &len, X86_PTR(Bytef, src), src_len, asked);
    }
    if (rc == Z_OK) X86_MEM32(len_at) = uint32_t(len);
    LOG_FIRST(8, "zlib: compress %u bytes to %lu at level %d (asked %d): %d", src_len, (unsigned long)len, level, asked, rc);
    ctx.eax = uint32_t(rc);
    ctx.esp += 4;
}

X86_FUNC(sub_00029371) {
    const uint32_t dest = Arg(ctx, base, 0), len_at = Arg(ctx, base, 1), src = Arg(ctx, base, 2),
                   src_len = Arg(ctx, base, 3);
    uLongf len = X86_MEM32(len_at);
    int rc = uncompress(X86_PTR(Bytef, dest), &len, X86_PTR(Bytef, src), src_len);
    if (rc == Z_OK) X86_MEM32(len_at) = uint32_t(len);
    LOG_FIRST(8, "zlib: uncompress %u bytes to %lu (%d)", src_len, (unsigned long)len, rc);
    ctx.eax = uint32_t(rc);
    ctx.esp += 4;
}
#endif  // CT_IMAGE_SC3
