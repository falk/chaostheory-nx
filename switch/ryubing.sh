#!/bin/bash
# ryubing.sh: the game under Ryubing (the Ryujinx fork), chaining images the way hbloader does on the console. Ryujinx
# has no loader to return to, so when the title relaunches into the other image ("relaunch: cannot chain to
# sdmc:/switch/chaostheory/<exe>.nro (no loader)") the next run starts that NRO, which reads hdd/launch.bin itself.
# Installs out/switch-deko/chaostheory.nro (sc3.xbe, the single player game) into the emulated SD card first; the
# disc goes in its game/ beside. A mission start relaunches it into itself, the next launch here.
#   -i NRO to start (default chaostheory)   -n most launches (default 4)
#   -t seconds per launch (default 240)   -o log folder (default out/ryubing)   -k keep the NROs on the SD card as they are
# env.txt in the SD folder holds the options (NAME=value lines); pad-<n>.txt, when there, becomes pad.txt for launch n,
# so XBE_PAD_SCRIPT=sdmc:/switch/chaostheory/pad.txt in env.txt plays one script per launch.
# Runs through kisak-switch-v2's run-ryubing-until.sh (Xvfb, NVIDIA Vulkan, the shared emulator lock); RYUBING_UNTIL to
# point elsewhere.
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
# Use the NVIDIA GPU even when the shared helper defaults to software Vulkan.
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json
export __NV_PRIME_RENDER_OFFLOAD=1
export __VK_LAYER_NV_optimus=NVIDIA_only
[ -f "$VK_DRIVER_FILES" ] || { echo "NVIDIA Vulkan driver not found: $VK_DRIVER_FILES"; exit 1; }
IMAGE=chaostheory; MAX=4; SECS=240; OUT=$REPO/out/ryubing; KEEP=0
while getopts i:n:t:o:k opt; do
    case $opt in i) IMAGE=$OPTARG ;; n) MAX=$OPTARG ;; t) SECS=$OPTARG ;; o) OUT=$OPTARG ;; k) KEEP=1 ;; *) sed -n 2,12p "$0"; exit 2 ;; esac
done
UNTIL=${RYUBING_UNTIL:-$HOME/Projects/kisak-switch-v2/scripts/platform/switch/run-ryubing-until.sh}
SD=${RYUJINX_CONFIG_DIR:-$HOME/.config/Ryujinx}/sdcard/switch/chaostheory
[ -x "$UNTIL" ] || { echo "no $UNTIL: set RYUBING_UNTIL"; exit 1; }
[ -d "$SD/game" ] || { echo "no $SD/game: put the disc's files there"; exit 1; }
if [ "$KEEP" != 1 ]; then
    for nro in chaostheory; do
        [ -f "$REPO/out/switch-deko/$nro.nro" ] && cp "$REPO/out/switch-deko/$nro.nro" "$SD/"
    done
fi
mkdir -p "$OUT"; OUT=$(realpath "$OUT")
next=$IMAGE
for ((n = 1; n <= MAX; n++)); do
    [ -f "$SD/$next.nro" ] || { echo "no $SD/$next.nro"; exit 1; }
    [ -f "$SD/pad-$n.txt" ] && cp "$SD/pad-$n.txt" "$SD/pad.txt"
    log=$OUT/run-$n-$next.log
    echo "launch $n: $next.nro -> $log"
    # from inside the wrapper's own repository, where it finds its root
    (cd "$(dirname "$UNTIL")" && "$UNTIL" "$SD/$next.nro" "$log" 'cannot chain to|ending the process|Guest stack trace' "$SECS") | tail -1 || true
    # the launch's screenshots (named by frame, so the next launch's would overwrite them)
    if compgen -G "$SD/shot_*.tga" >/dev/null; then mkdir -p "$OUT/shots-$n" && mv "$SD"/shot_*.tga "$OUT/shots-$n/"; fi
    if grep -aq 'Guest stack trace' "$log"; then echo "launch $n crashed: $log"; exit 1; fi
    chain=$(grep -ao 'cannot chain to sdmc:/switch/chaostheory/[^ ]*\.nro' "$log" | tail -1 | sed 's|.*/||; s|\.nro$||')
    [ -n "$chain" ] || { echo "launch $n ended without a relaunch"; exit 0; }
    next=$chain
done
echo "stopped after $MAX launches"
