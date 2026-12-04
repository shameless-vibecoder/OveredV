#!/bin/bash
# Automated run that drives the title from launch to the garage with the pad file and takes screenshots.
#   scripts/run_to_garage.sh [seconds=460] [shots_dir=work/shots]
# Presses: RIGHT+CROSS every 4 s from t=50 s (the three sign-in dialogs), then CROSS every 6 s from
# t=150 s (Basic Guide pages, then Start Game). Screenshots (spectacle, full screen) at t=200/300/400 s.
# Extra env for ./run.sh (ACV_GDB=1, SPURS_TRACE=1, ...) passes through. Needs a display.
DIR="$(cd "$(dirname "$0")/.." && pwd)"
SECS="${1:-460}"; SHOTS="${2:-$DIR/work/shots}"; mkdir -p "$SHOTS"
export PAD_FILE="$DIR/work/pad.txt"; : > "$PAD_FILE"
export ACV_AUTOPAD=0
STAMP="$(date +%Y%m%d-%H%M%S)"
(
  sleep 50; for i in $(seq 1 12); do sleep 4; echo 0x0020 >> "$PAD_FILE"; sleep 4; echo 0x4000 >> "$PAD_FILE"; done
  for i in $(seq 1 200); do sleep 6; echo 0x4000 >> "$PAD_FILE"
      t=$((146 + i * 6)); if [ $t -eq 200 ] || [ $t -eq 302 ] || [ $((t % 100)) -lt 6 -a $t -ge 398 ]; then
          command -v spectacle >/dev/null && spectacle -b -n -f -o "$SHOTS/$STAMP-$t.png" 2>/dev/null; fi
  done
) &
HELPER=$!
trap 'kill "$HELPER" 2>/dev/null' EXIT
timeout "$SECS" "$DIR/run.sh" > /dev/null 2>&1
echo "exit=$? log: $(ls -t "$DIR"/work/runs/*.log | head -1) shots: $SHOTS/$STAMP-*.png"
