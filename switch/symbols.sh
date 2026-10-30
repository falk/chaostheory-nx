#!/bin/bash
# symbols.sh: config/<image>.toml for each image in assets/ (USA), with the SDK's xbe_symbols: default.xbe ->
# config/game.toml, sc3.xbe -> config/sc3.toml. Each holds the XBE's library versions, its code sections and the XDK
# functions and data the host replaces. Run once before switch/recomp.sh. Misses and ambiguous names are listed and
# left at 0 (trapping stubs); it stops when the SDK has no signatures for the XBE's XDK build (Chaos Theory: 5849).
#   -s SDK folder (default sdk, then ../XboxXBE-Recomp)   -f overwrite existing configs (hand edits are lost)
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
SDK=$REPO/sdk; [ -d "$SDK" ] || SDK=$REPO/../XboxXBE-Recomp; FORCE=0
while getopts s:f opt; do
    case $opt in s) SDK=$OPTARG ;; f) FORCE=1 ;; *) sed -n 2,6p "$0"; exit 2 ;; esac
done
SDK=$(realpath "$SDK"); T=$REPO/out/switch/tools
[ -f "$REPO/assets/default.xbe" ] || { echo "no assets/default.xbe: put your own USA game files in assets/"; exit 1; }
unset CC CXX CFLAGS CXXFLAGS LDFLAGS
cmake -S "$REPO/switch/tools" -B "$T" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDK="$SDK" >/dev/null
cmake --build "$T" --target xbe_symbols
mkdir -p "$REPO/config"
cd "$REPO"
for pair in default.xbe:game sc3.xbe:sc3; do
    xbe=${pair%%:*} name=${pair##*:}
    if [ ! -f "assets/$xbe" ]; then echo "no assets/$xbe: config/$name.toml skipped"; continue; fi
    if [ "$FORCE" != 1 ] && [ -f "config/$name.toml" ]; then echo "config/$name.toml exists (hand edits?): -f to overwrite"; continue; fi
    "$T/xbe_symbols" "assets/$xbe" "$SDK/xdk" --out "config/$name.toml" --name "$name"
    echo "wrote config/$name.toml"
done
