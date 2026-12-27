#!/usr/bin/env bash
# Replay rapid changes and exit the live window while its workers may be active.
set -euo pipefail

if (($# != 3)); then
  echo "Usage: $0 CHARTPLOTTER PREPARED-CACHE OUTPUT-LOG" >&2
  exit 2
fi
viewer=$1
cache=$2
log=$3
"$viewer" --skip-setup --cache-dir "$cache" --offline --basemap-only --no-relief --profile \
  --view 23.24,59.54,26.76,60.70 --size 1000x700 --prepare-jobs 4 \
  --managed-cpu-mib 64 --chart-cache-mib 16 --gpu-memory-mib 64 --gpu-cache-mib 16 >"$log" 2>&1 &
plotter_pid=$!
trap 'if kill -0 "$plotter_pid" 2>/dev/null; then kill "$plotter_pid"; fi' EXIT
window=""
for ((attempt = 0; attempt < 50; ++attempt)); do
  if ! kill -0 "$plotter_pid" 2>/dev/null; then break; fi
  match=$(xdotool search --onlyvisible --name 'BBN Chartplotter' 2>/dev/null | head -n 1 || true)
  if [[ -n "$match" ]]; then window=$match; break; fi
  sleep 0.1
done
test -n "$window"
xdotool windowfocus "$window"

for ((cycle = 0; cycle < 8; ++cycle)); do
  xdotool mousemove --window "$window" 500 350 click --repeat 28 --delay 0 4
  xdotool mousemove --window "$window" 380 320 mousedown 1 mousemove --window "$window" 675 390 mouseup 1
  xdotool key --repeat 4 --delay 0 e w
  xdotool mousemove --window "$window" 500 350 click --repeat 54 --delay 0 5
  xdotool mousemove --window "$window" 675 390 mousedown 1 mousemove --window "$window" 380 320 mouseup 1
  xdotool key --repeat 4 --delay 0 q s
  xdotool mousemove --window "$window" 500 350 click --repeat 26 --delay 0 4
done
xdotool click --repeat 14 --delay 0 4 key Escape
wait "$plotter_pid"
if grep -Eq 'Validation Error|VUID-[^ ]+|SYNC-HAZARD|ERROR: (AddressSanitizer|LeakSanitizer)|runtime error:' "$log"; then
  cat "$log"
  exit 1
fi
grep -F 'Basemap runtime | resolution ' "$log"
