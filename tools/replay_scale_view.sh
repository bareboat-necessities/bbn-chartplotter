#!/usr/bin/env bash
# Replay the same pan, zoom, rotation and tilt sequence against a warm cache.
set -euo pipefail

"$@" &
plotter=$!
trap 'if kill -0 "$plotter" 2>/dev/null; then kill "$plotter"; fi' EXIT
window=""
for ((attempt = 0; attempt < 80; ++attempt)); do
    kill -0 "$plotter"
    window=$(xdotool search --all --pid "$plotter" --onlyvisible --name 'BBN Chartplotter' | head -n 1 || true)
    if [[ -n "$window" ]]; then break; fi
    sleep 0.1
done
test -n "$window"
xdotool windowfocus "$window"
# Allow prepared pages to arrive before collecting the interaction workload.
sleep 2
for ((cycle = 0; cycle < 6; ++cycle)); do
    xdotool mousemove --window "$window" 600 400 click --repeat 3 --delay 170 5
    xdotool mousemove --window "$window" 570 360 mousedown 1 mousemove --window "$window" 640 435 mouseup 1
    xdotool key --repeat 3 --delay 170 e w
    xdotool mousemove --window "$window" 600 400 click --repeat 3 --delay 170 4
    xdotool mousemove --window "$window" 640 435 mousedown 1 mousemove --window "$window" 570 360 mouseup 1
    xdotool key --repeat 3 --delay 170 q s
done
xdotool key Escape
wait "$plotter"
