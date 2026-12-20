#!/bin/bash
# recomp.sh: generated/<image>, the C++ of each image with a config (switch/symbols.sh): config/game.toml (default.xbe)
# -> generated/game, config/sc3.toml (sc3.xbe) -> generated/sc3; run once, and again when the SDK's recompiler or a
# config changes. Builds xbe_recomp for this machine in out/switch/tools (also the
# toml++ headers the Switch builds use).   -s SDK folder (default pinned fork)
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
SDK=
while getopts s: opt; do
    case $opt in s) SDK=$OPTARG ;; *) sed -n 2,5p "$0"; exit 2 ;; esac
done
if [ -n "$SDK" ]; then SDK=$(realpath "$SDK"); fi
T=$REPO/out/switch/tools
[ -f "$REPO/assets/default.xbe" ] || { echo "no assets/default.xbe: put your own USA game files in assets/"; exit 1; }
unset CC CXX CFLAGS CXXFLAGS LDFLAGS
cmake -S "$REPO/switch/tools" -B "$T" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDK="$SDK" >/dev/null
SDK=$(cat "$T/sdk_dir.txt")
cmake --build "$T"
rm -f "$T/translated-sdk" "$T/translated-sdk-dir"
cd "$REPO"
[ -f config/game.toml ] || { echo "no config/game.toml: run switch/symbols.sh"; exit 1; }
for name in game sc3; do
    [ -f "config/$name.toml" ] || continue
    cfg="config/$name.toml"
    if [ "$name" = sc3 ]; then
        python3 "$SDK/tools/recomp/switch_config.py" "$cfg" out/sc3-switch.toml \
            --native src --native switch/headless --native switch/deko3d --rep-inline --opt-in-leaves
        cfg=out/sc3-switch.toml
    fi
    "$T/xbe_recomp" "$cfg" --xdk "$SDK/xdk"
    echo "generated $REPO/generated/$name"
done
# Only reuse completed translations with the matching runtime and Docker revision.
printf '%s\n' "$SDK" > "$T/translated-sdk-dir"
printf '%s\n' "${SDK_REV:-}" > "$T/translated-sdk"
