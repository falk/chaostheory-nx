#!/bin/bash
# recomp.sh: generated/<image>, the C++ of each image with a config (switch/symbols.sh): config/game.toml (default.xbe)
# -> generated/game, config/sc3.toml (sc3.xbe) -> generated/sc3; run once, and again when the SDK's recompiler or a
# config changes. Builds xbe_recomp for this machine in out/switch/tools (also the
# toml++ headers the Switch builds use).   -s SDK folder (default sdk, then ../XboxXBE-Recomp)
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
SDK=$REPO/sdk; [ -d "$SDK" ] || SDK=$REPO/../XboxXBE-Recomp
while getopts s: opt; do
    case $opt in s) SDK=$OPTARG ;; *) sed -n 2,5p "$0"; exit 2 ;; esac
done
SDK=$(realpath "$SDK"); T=$REPO/out/switch/tools
[ -f "$REPO/assets/default.xbe" ] || { echo "no assets/default.xbe: put your own USA game files in assets/"; exit 1; }
unset CC CXX CFLAGS CXXFLAGS LDFLAGS
cmake -S "$REPO/switch/tools" -B "$T" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDK="$SDK" >/dev/null
cmake --build "$T"
cd "$REPO"
[ -f config/game.toml ] || { echo "no config/game.toml: run switch/symbols.sh"; exit 1; }
for name in game sc3; do
    [ -f "config/$name.toml" ] || continue
    "$T/xbe_recomp" "config/$name.toml" --xdk "$SDK/xdk"
    echo "generated $REPO/generated/$name"
done
