#!/bin/bash
# Run to the Select Mission screen like run_to_garage.sh, then play a list of pad steps, taking a
# screenshot after each. Steps: "MASK HOLD WAIT LABEL [LX LY]" per line on stdin (hex mask, polls held,
# seconds to wait before the screenshot, label for the file name; optional left-stick
# axes are 0..255, with 128 at centre).
#   scripts/run_explore.sh [secs=900] [start_at=470] < steps.txt
DIR="$(cd "$(dirname "$0")/.." && pwd)"
SECS="${1:-900}"; START="${2:-470}"; SHOTS="$DIR/work/shots/explore-$(date +%Y%m%d-%H%M%S)"; mkdir -p "$SHOTS"
export PAD_FILE="$DIR/work/pad.txt"; : > "$PAD_FILE"; export ACV_AUTOPAD=0
STEPS="$(cat)"
(
  sleep 50; for i in $(seq 1 12); do sleep 4; echo 0x0020 > "$PAD_FILE"; sleep 4; echo 0x4000 > "$PAD_FILE"; done
  t=146; while [ $t -lt $((START - 6)) ]; do sleep 6; echo 0x4000 > "$PAD_FILE"; t=$((t + 6)); done
  sleep $((START - t)); spectacle -b -n -f -o "$SHOTS/00-start.png" 2>/dev/null
  n=1; while read -r mask hold wait label lx ly; do
      [ -z "$mask" ] && continue
      echo "$mask $hold $lx $ly" > "$PAD_FILE"; sleep "$wait"
      spectacle -b -n -f -o "$SHOTS/$(printf %02d $n)-$label.png" 2>/dev/null; n=$((n + 1))
  done <<< "$STEPS"
) &
HELPER=$!; trap 'kill "$HELPER" 2>/dev/null' EXIT
timeout "$SECS" "$DIR/run.sh" > /dev/null 2>&1
echo "exit=$? log: $(ls -t "$DIR"/work/runs/*.log | head -1) shots: $SHOTS"
