// sc3.xbe's zlib (1.1.3, linked in) by the host's: the saves are deflated by the save thread, which the translated
// deflate keeps busy for many seconds at a mission's first autosave. Both are cdecl and leave the caller's stack
// as it was; any valid deflate stream inflates the same, so the host's output (a newer zlib) reads back anywhere.
//   sub_00024FAA  compress2(dest, &destLen, src, srcLen, level)
//   sub_00029371  uncompress(dest, &destLen, src, srcLen)
#ifdef CT_IMAGE_SC3
#include <zlib.h>

#include "core/log.h"
#include "cpu/x86_ops.h"

namespace {

uint32_t Arg(X86Context& ctx, uint8_t* base, int i) { return X86_MEM32(ctx.esp + 4 + 4 * uint32_t(i)); }

}  // namespace

X86_FUNC(sub_00024FAA) {
    const uint32_t dest = Arg(ctx, base, 0), len_at = Arg(ctx, base, 1), src = Arg(ctx, base, 2),
                   src_len = Arg(ctx, base, 3);
    const int level = int32_t(Arg(ctx, base, 4));
    uLongf len = X86_MEM32(len_at);
    int rc = compress2(X86_PTR(Bytef, dest), &len, X86_PTR(Bytef, src), src_len, level);
    if (rc == Z_OK) X86_MEM32(len_at) = uint32_t(len);
    LOG_FIRST(8, "zlib: compress %u bytes to %lu (%d)", src_len, (unsigned long)len, rc);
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
