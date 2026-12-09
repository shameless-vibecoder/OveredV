#!/usr/bin/env bash
# Repeatable frame-time benchmark: boot, drive the menus with PAD_FILE into Story Mission 00
# (night city: intro cutscene, then the AC standing in the street), log every present interval.
#
#   scripts/dev/bench_story00.sh <tag> [seconds-after-sortie, default 130]
#
# Needs, under $BENCH_DIR (default ~/.cache/overedv-bench):
#   AppDir/          a copy of work/AppDir with the host binary under test in usr/bin/OveredV
#   data/            a DISPOSABLE copy of an OveredV data folder (gamedata/, shader_cache/), with
#                    net_mode=offline in gamedata/acv_launcher.ini and no account file
#   savedata.orig/   pristine copy of data/gamedata/savedata, restored before every run
# The save must have Story 00 available ("Urban Area" third in the area list).
#
# Environment:
#   BENCH_SO=<file>      game module to load (default: whatever data/gamedata/acv_paths.env names)
#   BENCH_CPUS=0-7       restrict the game to these CPUs (4 cores / 8 threads ~ a handheld)
#   BENCH_PERF=1         also record a 20 s `perf` CPU profile of the steady section
#   ACV_BENCH_PROF=<delay_s>,<seconds>,<prefix>   render-phase + guest-wait session (port/acv_fps.cpp);
#                        the steady section starts about 200 s after launch
#   anything else (runtime knobs) is passed through to the game.
#
# Output: frames_<tag>.log, mark_<tag>.txt, cpu_<tag>.txt, shots/<tag>_*.jpg, then a table of
# 10-second buckets since the sortie (0-60 s = cutscene, 70 s on = steady gameplay view).
# The game runs under a kill timer and is stopped by process group.
set -u
B="${BENCH_DIR:-$HOME/.cache/overedv-bench}"
HERE="$(cd "$(dirname "$0")" && pwd)"
tag="${1:?usage: bench_story00.sh <tag> [seconds]}"; secs="${2:-130}"
mkdir -p "$B/shots"

pad()  { echo "$*" > "$B/pad.txt"; }
gpid() { pgrep -x OveredV | head -1; }
shot() {
    command -v spectacle >/dev/null 2>&1 || return 0
    spectacle -b -n -f -o "$B/shots/full.png" 2>/dev/null || return 0
    python3 - "$B/shots/full.png" "$B/shots/$1.jpg" <<'PY' 2>/dev/null || true
import sys
from PIL import Image
im = Image.open(sys.argv[1]); im.thumbnail((1920, 1080)); im.convert('RGB').save(sys.argv[2], quality=80)
PY
}
killgame() {
    local p g; p="$(gpid)"; [ -n "$p" ] || return 0
    g="$(ps -o pgid= -p "$p" | tr -d ' ')"
    python3 -c "import os,signal,time
try:
    os.killpg($g, signal.SIGTERM); time.sleep(3); os.killpg($g, signal.SIGKILL)
except ProcessLookupError: pass"
}

[ -z "$(gpid)" ] || { echo "OveredV is already running" >&2; exit 1; }
if [ -n "${BENCH_SO:-}" ]; then
    sed -i "s#^export PS3_GAME_MODULE=.*#export PS3_GAME_MODULE=\"$BENCH_SO\"#" "$B/data/gamedata/acv_paths.env"
fi
rm -rf "$B/data/gamedata/savedata" && cp -a "$B/savedata.orig" "$B/data/gamedata/savedata"
: > "$B/pad.txt"
(
    export OVEREDV_DATA_DIR="$B/data" ACV_SKIP_MENU=1 PAD_FILE="$B/pad.txt" ACV_FRAME_LOG="$B/frames_$tag.log"
    # shellcheck disable=SC2086
    nohup setsid timeout -k 5 "$((secs + 200))" ${BENCH_CPUS:+taskset -c $BENCH_CPUS} "$B/AppDir/AppRun" > "$B/run.out" 2>&1 &
)
# News screen -> world map -> Start Mission -> Urban Area -> Story 00 marker -> briefing -> sortie.
sleep 45; pad 0x0008; sleep 12; pad 0x2000; sleep 2; pad 0x4000; sleep 14
pad 0x4000; sleep 6; pad 0x0040 4; sleep 2; pad 0x0040 4; sleep 3; pad 0x4000; sleep 5
pad 0 19 0 128; sleep 3; pad 0 19 128 0; sleep 3; shot "${tag}_map"
pad 0x4000; sleep 6; pad 0x4000; sleep 7; pad 0x4000; sleep 5; pad 0x0080 4; sleep 2
wc -l < "$B/frames_$tag.log" > "$B/mark_$tag.txt"
pad 0x4000
sleep 20; shot "${tag}_a"; sleep 60; shot "${tag}_b"
if [ -n "${BENCH_PERF:-}" ]; then
    perf record -e cpu-clock:u -F 1999 -p "$(gpid)" -o "$B/perf_$tag.data" -- sleep 20 >/dev/null 2>&1
    sleep "$((secs - 100))"
else
    sleep "$((secs - 80))"
fi
shot "${tag}_c"
p="$(gpid)"
[ -n "$p" ] && top -H -b -n 1 -p "$p" | awk 'NR>7 && $9+0>20 {printf "%s ", $9}' > "$B/cpu_$tag.txt"
killgame
python3 "$HERE/bench_report.py" "$B" "$tag"
