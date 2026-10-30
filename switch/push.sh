#!/bin/bash
# push.sh: the NRO to the console by nxlink (saved as sdmc:/switch/chaostheory/chaostheory.nro, which the mission
# relaunch starts), its log streamed to out/nxlink/<name>.log, then a listener on nxlink's port 28771 for the log of
# each instance the game relaunches into (relaunch.cpp passes the nxlink host on). Holds the console lock shared with
# the other ports' sessions for the whole run.
#   switch/push.sh <name> [NAME=value ...]      e.g. switch/push.sh run6 CT_ZERO_COPY=0
# Ends after 90 minutes, or with Ctrl+C.
set -u
REPO=$(cd "$(dirname "$0")/.." && pwd)
NAME=${1:?log name}; shift
LOG=$REPO/out/nxlink/$NAME.log
SWITCH_IP=${SWITCH_IP:-$(cat "$REPO/out/switch-ip" 2>/dev/null)}
[ -n "$SWITCH_IP" ] || { echo "SWITCH_IP not set (or put the address in out/switch-ip)"; exit 2; }
NXLINK=${NXLINK:-$(command -v nxlink || echo /opt/devkitpro/tools/bin/nxlink)}
mkdir -p "$REPO/out/nxlink"
exec flock "$HOME/Experiments/black-agents/console.lock" bash -c '
    "$0" -a "$1" -p chaostheory/chaostheory.nro -s "$2/out/switch-deko/chaostheory.nro" "${@:4}" > "$3" 2>&1
    echo "=== relaunched instances" >> "$3"
    timeout 5400 nc -lk 28771 >> "$3" 2>&1
' "$NXLINK" "$SWITCH_IP" "$REPO" "$LOG" "$@"
