#!/bin/bash
# docker/build.sh: chaostheory.nro (sc3.xbe, single player) built in Docker, so only Docker is needed on this machine. Needs your own game's
# default.xbe and sc3.xbe in assets/ (USA). The image (chaostheory-nx-builder) is made on first use and again
# when the pinned SDK commit changes; the recompiled code and objects stay in generated/ and out/ for the next build.
#   DEBUG, PROFILE, PROF, RENDER_THREAD=0, JOBS and EXTRA_CXXFLAGS are passed on to switch/build.sh
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
for xbe in default.xbe sc3.xbe; do
    [ -f "$REPO/assets/$xbe" ] || { echo "no assets/$xbe: put the files of your own copy of the game in assets/"; exit 1; }
done
SDK_REV=$(sed -n 's/.*GIT_TAG \([a-f0-9]\{40\}\)).*/\1/p' "$REPO/switch/tools/recompiler.cmake")
[ ${#SDK_REV} -eq 40 ] || { echo "no pinned SDK commit (GIT_TAG) in switch/tools/recompiler.cmake"; exit 1; }
IMAGE=chaostheory-nx-builder:${SDK_REV:0:12}
docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -t "$IMAGE" --build-arg SDK_REV="$SDK_REV" -f "$REPO/docker/Dockerfile" "$REPO"
docker run --rm -u "$(id -u):$(id -g)" -v "$REPO:/work" \
    -e SDK_REV="$SDK_REV" -e DEBUG -e PROFILE -e PROF -e RENDER_THREAD -e JOBS -e EXTRA_CXXFLAGS "$IMAGE" bash -c '
    set -e
    # the recompiler config, written once from default.xbe (switch/symbols.sh); hand edits to it are kept
    [ -f config/game.toml ] && [ -f config/sc3.toml ] || switch/symbols.sh -s /opt/xbe-sdk
    # recompile when there is no recompiler or generated code yet, or an xbe or a config is newer than it
    stale=0
    [ "$(cat out/switch/tools/translated-sdk 2>/dev/null)" = "$SDK_REV" ] || stale=1
    [ -x out/switch/tools/xbe_recomp ] || stale=1
    for pair in default.xbe:game sc3.xbe:sc3; do
        xbe=${pair%%:*} name=${pair##*:}; m=generated/$name/x86_func_mapping.cpp
        [ -f config/$name.toml ] || continue
        if [ ! -f $m ] || [ assets/$xbe -nt $m ] || [ config/$name.toml -nt $m ]; then stale=1; fi
        # A new native override changes which guest calls can be summarized.
        if [ "$name" = sc3 ]; then
            python3 /opt/xbe-sdk/tools/recomp/switch_config.py "config/$name.toml" out/sc3-check.toml \
                --native src --native switch/headless --native switch/deko3d --rep-inline --opt-in-leaves
            cmp -s out/sc3-check.toml out/sc3-switch.toml || stale=1
        fi
    done
    [ $stale = 0 ] || switch/recomp.sh -s /opt/xbe-sdk
    # the one NRO: chaostheory.nro, from sc3.xbe (single player)
    UAM=/opt/uam switch/build.sh -s /opt/xbe-sdk -i sc3'
