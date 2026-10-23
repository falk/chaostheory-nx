// Hooks for both images (default.xbe and sc3.xbe); those of sc3.xbe alone go in sc3_hooks.cpp
//
// Replace a recompiled function with X86_FUNC(sub_XXXXXXXX) { ... }, reach the original through
// __imp__sub_XXXXXXXX(ctx, base).
#include <cstdlib>
#include <cstring>
#include <string>
#include <strings.h>
#include <utility>

#include "kernel/kernel.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {
// Copies of the disc's files on the utility drive (z:) that the game reads but nothing writes here; they hold the
// disc's bytes, so they are read from the disc.
// - The mission streamers (FStreamers, sc3.xbe: a mission's textures and static meshes from <map>_tex.bin and _sm.bin)
//   open z:\Default\LMaps\<map>\ whenever the file table has no disc entry for them (0x223515), as at the start of every
//   mission. Without the copies the stream file set came up empty, each request got a null reader that never
//   completes, and the mission start waited forever (0x224C74..0x224CC7).
// - The sound engine (DARE) streams only from banks on the hard disk (0x3CA4D3 takes a path on Z: or T:, else "is not
//   found on xbox hard disc"); its locator looks in z:\Default\Sounds before d: (0x25D38E). Without the copies every
//   mission bank (ambience, the level's voices) went unregistered, so each sound voice from one failed its
//   GetDSStreamingBuffer (0x3C1BF1), was dropped without releasing its DirectSound stream, and the streams piled up
//   (about six a second, the mixer's time with them) while the sounds stayed silent.
// Only opens that read are redirected (runtime/kernel/files.cpp): the game also refreshes these copies, creating each
// on z: over again, and a redirected create once cut the disc's own STREAM.SS2, banks and lightmaps to nothing (the
// disc's folder is read only since, as the disc is).
constexpr std::pair<const char*, const char*> kCopies[] = {
    {"z:\\Default\\LMaps\\", "d:\\Default\\LMaps\\"},
    {"z:\\Default\\Sounds\\", "d:\\Default\\Sounds\\"},
};

const char* UtilityDriveMap(const char* name) {
    for (const auto& [copy, disc] : kCopies) {
        size_t n = std::strlen(copy);
        if (strncasecmp(name, copy, n)) continue;
        static thread_local std::string path;
        path = std::string(disc) + (name + n);
        return path.c_str();
    }
    return nullptr;
}

// CT_SKIP_FILMS=1: the Bink films (D:\Default\Videos\*.bik, VideosPal) open a name that is not on the disc, so each
// fails as it starts and the game goes on without it.
const char* SkipFilm(const char* name) {
    static const bool skip = [] {
        const char* e = std::getenv("CT_SKIP_FILMS");
        return e && *e == '1';
    }();
    if (!skip) return nullptr;
    size_t n = std::strlen(name);
    if (n < 4 || strcasecmp(name + n - 4, ".bik")) return nullptr;
    return "D:\\Default\\Videos\\skipped-film.bik";
}

const char* Redirect(const char* name) {
    if (const char* other = UtilityDriveMap(name)) return other;
    return SkipFilm(name);
}
const bool g_redirect = (kernel::g_redirect_file = Redirect, true);
}  // namespace
