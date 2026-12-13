#!/bin/bash
# build.sh: one image's NRO, the game drawn with deko3d (switch/deko3d), the Switch build to play
#   -i image: sc3 (sc3.xbe -> chaostheory.nro, the default: the game is single player only) or game (default.xbe ->
#      default.nro, the boot logos and versus, not part of it); generated/<image>
#   -s SDK folder (default pinned fork)   -g generated code (default generated/<image>)   -o out folder (default out/switch-deko)
#   PROF=0: without the console profiler (in by default, idle unless CT_PROF=1 is passed)
#   RENDER_THREAD=1: the renderer on a thread of its own (src/d3d/render_thread.cpp), else on the title's D3D thread
# Generated code with clang, host code with devkitA64's GCC, linked by devkitA64 with libnx, deko3d and UAM
# (build-uam.sh first).
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
SDK=""
OUT=$REPO/out/switch-deko; IMAGE=sc3; GEN=
while getopts i:s:g:o: opt; do
    case $opt in i) IMAGE=$OPTARG ;; s) SDK=$OPTARG ;; g) GEN=$OPTARG ;; o) OUT=$OPTARG ;; *) sed -n 2,7p "$0"; exit 2 ;; esac
done
GEN=${GEN:-$REPO/generated/$IMAGE}
# the NRO is named as app::kGame.images names the image's executable (src/common/game_info.cpp)
NAME=$([ "$IMAGE" = sc3 ] && echo chaostheory || echo default)
[ -f "$GEN/x86_func_mapping.cpp" ] || { echo "no generated code in $GEN: run switch/recomp.sh"; exit 1; }
# The SC3 section hook is linked even when capture is disabled at runtime.
# Reject stale call summaries here, before the SDK startup check on console.
if [ "$IMAGE" = sc3 ] && [ "${RENDER_THREAD:-1}" = 1 ] &&
   grep -Eq '\{[[:space:]]*sub_0027363C[[:space:]]*,[[:space:]]*__imp__sub_0027363C[[:space:]]*,' "$GEN/x86_func_mapping.cpp"; then
    echo "stale call summary for sub_0027363C in $GEN. Regenerate SC3 with native_sources covering src/game/hot_section.cpp (switch/recomp.sh)." >&2
    exit 1
fi
: "${DEVKITPRO:?devkitPro is needed}"
UAM=${UAM:-$REPO/out/switch-deko/uam}
[ -f "$UAM/libuam.a" ] || { echo "no $UAM/libuam.a: run switch/build-uam.sh"; exit 1; }
if [ -z "$SDK" ]; then
    SDK=$(cat "$REPO/out/switch/tools/translated-sdk-dir" 2>/dev/null) || SDK=
    [ -f "$SDK/runtime/cpu/x86_ops.h" ] || { echo "Run switch/recomp.sh first or pass -s SDK" >&2; exit 1; }
fi
SDK=$(realpath "$SDK"); GEN=$(realpath "$GEN"); mkdir -p "$OUT/gen"; OUT=$(realpath "$OUT")
A64=$DEVKITPRO/devkitA64; NX=$DEVKITPRO/libnx; H=$SDK/harness; RT=$SDK/runtime; SW=$REPO/switch/headless; DK=$REPO/switch/deko3d
GCCVER=$("$A64/bin/aarch64-none-elf-gcc" -dumpversion)
[ -z "$TOML" ] && [ -d "$REPO/out/switch-deko/toml/include/toml++" ] && TOML=$REPO/out/switch-deko/toml/include
TOML=${TOML:-$REPO/out/switch/tools/_deps/tomlplusplus-src/include}
[ -d "$TOML" ] || { echo "toml++ headers not found: set TOML to tomlplusplus/include"; exit 1; }
JOBS=${JOBS:-$(nproc)}
RTHREAD=${RENDER_THREAD:-1}
unset CC CXX AR CFLAGS CXXFLAGS CPPFLAGS LDFLAGS

COMMON="-std=gnu++20 -O2 -g ${EXTRA_CXXFLAGS:-} -fno-omit-frame-pointer -fPIE -ffunction-sections -fdata-sections -fno-strict-aliasing -ffp-contract=off -D__SWITCH__"
CLANG="clang++ --target=aarch64-none-elf -mcpu=cortex-a57 $COMMON -fno-math-errno -w -nostdinc++
    -isystem $A64/aarch64-none-elf/include/c++/$GCCVER -isystem $A64/aarch64-none-elf/include/c++/$GCCVER/aarch64-none-elf
    -isystem $A64/aarch64-none-elf/include"
GXX="$A64/bin/aarch64-none-elf-g++ -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft $COMMON -fexceptions"
# PROF=0 leaves out the console sampling profiler (switch/headless/ct_prof.cpp); in, it starts only for CT_PROF=<mode>
[ "${PROF:-1}" = 1 ] && GXX="$GXX -DCT_PROF_BUILD"
HOSTINC="-I$REPO/src -I$RT -I$GEN -I$H -I$H/compat -I$SW -I$DK -I$NX/include -I$TOML -DXBE_RAW_VERTICES=1 -DXBE_RENDER_THREAD=$RTHREAD
    -DCT_DEKO3D -isystem $DEVKITPRO/portlibs/switch/include -include $H/compat/windows.h -include $SW/ct_compat.h"
# the image's own hooks (src/game/sc3_hooks.cpp)
[ "$IMAGE" = sc3 ] && HOSTINC="$HOSTINC -DCT_IMAGE_SC3"
UAMINC="-I$UAM/src/source -I$UAM/src/mesa-imported"
# the shader compiler's identity (UAM revision and our patch): the shader cache keeps only what this one made
UAM_ID=$({ grep -m1 '^REV=' "$REPO/switch/build-uam.sh"; cat "$REPO/switch/deko3d/uam-library.patch"; } | sha256sum | cut -c1-16)
HOSTINC="$HOSTINC -DCT_UAM_ID=\"$UAM_ID\""

# Cache both the compile configuration and headers, so verification flags and
# SDK/header edits cannot silently link stale objects from an earlier build.
gen_key=$({ printf '%s\n' "$CLANG" "$RT" "$GEN"; find "$RT/cpu" "$GEN" -maxdepth 1 -name '*.h' -type f -print0 | sort -z | xargs -0 sha256sum; } | sha256sum | cut -c1-16)
GENOBJ=$OUT/gen-$gen_key
host_key=$({ printf '%s\n' "$GXX" "$HOSTINC"; find "$RT" "$REPO/src" "$SW" "$DK" "$H" "$GEN" -type f \( -name '*.h' -o -name '*.inc' \) -print0 | sort -z | xargs -0 sha256sum; } | sha256sum | cut -c1-16)
HOST=$OUT/host-$host_key
mkdir -p "$GENOBJ" "$HOST"

# generated code: an object is rebuilt when its partition is newer
export CLANG RT GEN OUT GENOBJ
ls "$GEN"/x86_recomp.*.cpp "$GEN"/x86_func_mapping.cpp | xargs -P "$JOBS" -I{} sh -c '
    o="$GENOBJ/$(basename {} .cpp).o"; [ "$o" -nt {} ] && exit 0
    $CLANG -I"$RT" -I"$GEN" -c {} -o "$o.tmp" && mv "$o.tmp" "$o"'

# host code: the headless build's sources with this renderer for the null one
# sc3.xbe's Bink library is replaced whole (src/game/bink.cpp), the SDK's adjustments to it left out
NOBINK=$([ "$IMAGE" = sc3 ] && echo '|/xdk/bink.cpp')
SRC="$(ls "$RT"/*/*.cpp | grep -Ev "/runtime/app/|/core/input.cpp|/gpu/(backend_common|d3d11|d3d12|render_thread|spirv|texturedumper|vulkan|vulkan_api).cpp|/audio/xaudio2.cpp|/xdk/(d3d8|dsound).cpp$NOBINK")
     $RT/app/game_files.cpp
     $(ls "$REPO"/src/*/*.cpp | grep -Ev '/src/(audio/xaudio2|d3d/d3d12|common/(monitor|cursor|mouse_keyboard|gyro|focus_pause|menu|game_files)).cpp' |
       { [ "$RTHREAD" = 1 ] && cat || grep -v /src/d3d/render_thread.cpp; })
     $H/app_headless.cpp $H/reference_renderer.cpp
     $(ls "$SW"/*.cpp) $(ls "$DK"/*.cpp)"
objs=(); compile_jobs=()
for f in $SRC; do
    o=$HOST/$(echo "${f#/}" | tr / _ | sed 's/\.cpp$/.o/'); objs+=("$o")
    # headers of this renderer count for its own sources
    if [ -s "$o" ] && [ "$o" -nt "$f" ]; then
        case $f in "$DK"/*) [ -z "$(find "$DK" -name '*.h' -newer "$o")" ] && continue ;; *) continue ;; esac
    fi
    echo "compile ${f#$REPO/}"
    extra=""; case $f in */shader_cache.cpp) extra=$UAMINC ;; esac
    ( $GXX $HOSTINC $extra -c "$f" -o "$o.tmp" && mv "$o.tmp" "$o" ) &
    compile_jobs+=("$!")
    [ "$(jobs -r | wc -l)" -ge "$JOBS" ] && wait -n
done
for j in "${compile_jobs[@]}"; do wait "$j" || exit 1; done

"$A64/bin/aarch64-none-elf-g++" -specs="$NX/switch.specs" -g -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE \
    -Wl,--gc-sections -Wl,--wrap=__cxa_throw -Wl,--wrap=threadCreate -Wl,--wrap=threadClose -Wl,--wrap=dkMemBlockCreate -Wl,--wrap=_ZN6kernel8RelaunchEPKc -Wl,--wrap=_ZN6kernel8ShutdownEi -Wl,-Map,"$OUT/$NAME.map" "${objs[@]}" "$GENOBJ"/*.o "$UAM/libuam.a" \
    -L"$DEVKITPRO/portlibs/switch/lib" -lavcodec -lswresample -lavutil -ldav1d -lz \
    -L"$NX/lib" -ldeko3d -lnx -o "$OUT/$NAME.elf"
"$DEVKITPRO/tools/bin/nacptool" --create "Splinter Cell Chaos Theory" "chaostheory-nx" "0.1" "$OUT/$NAME.nacp" >/dev/null
# the profiler's function table of this very build in the romfs (switch/headless/ct_prof.cpp reads it there)
mkdir -p "$OUT/romfs-$NAME" && python3 "$REPO/switch/tools/prof_sym.py" "$OUT/$NAME.elf" "$OUT/romfs-$NAME/chaostheory.sym" >/dev/null
"$DEVKITPRO/tools/bin/elf2nro" "$OUT/$NAME.elf" "$OUT/$NAME.nro" --nacp="$OUT/$NAME.nacp" --romfsdir="$OUT/romfs-$NAME" >/dev/null
echo "built $OUT/$NAME.nro"
