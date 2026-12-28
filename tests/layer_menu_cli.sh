#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?usage: layer_menu_cli.sh PLOTTER}")
# Status assertions below match English viewer labels.
export LC_ALL=C.UTF-8 CHART_API_STATUS_TRACE=1
work=$(mktemp -d)
log="$work/plotter.log"
plotter_pid=
window=
cleanup() {
    local status=$?
    if (( status != 0 )); then
        [[ -z "$window" ]] || xdotool getwindowname "$window" >&2 || true
        cat "$log" >&2
    fi
    if [[ -n "$plotter_pid" ]]; then
        kill "$plotter_pid" 2>/dev/null || true
        wait "$plotter_pid" 2>/dev/null || true
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT

read_status() {
    grep '^Viewer status | ' "$log" | tail -1
}

status_contains() {
    [[ $(read_status) == *"$1"* ]]
}

status_equals() {
    [[ $(read_status) == "$1" ]]
}

settled_view() {
    [[ $(read_status) == *' m/px' ]]
}

wait_for() {
    local description=$1 deadline=$((SECONDS + 10))
    shift
    until "$@"; do
        if (( SECONDS >= deadline )) || ! kill -0 "$plotter_pid" 2>/dev/null; then
            printf 'Chartplotter did not reach %s.\n' "$description" >&2
            return 1
        fi
        sleep 0.05
    done
}

wait_for_menu() {
    wait_for 'the layer menu' status_contains ' | Layers menu'
}

open_menu() {
    xdotool key shift+l
    wait_for_menu
}

"$plotter" --skip-setup --offline --basemap-only --no-basemap --view=-10,40,10,55 \
    --touch-crosshair --size 800x600 --cache-dir "$work/cache" > "$work/plotter.log" 2>&1 &
plotter_pid=$!
window=$(timeout 10s xdotool search --sync --limit 1 --onlyvisible --name '^BBN Chartplotter')
xdotool windowfocus --sync "$window"
wait_for 'the starting view' settled_view
normal_status=$(read_status)
[[ $(xdotool getwindowname "$window") == 'BBN Chartplotter' ]]
xdotool key ctrl+s
wait_for 'hidden status bar' status_equals 'Viewer status | Hidden'
xdotool key ctrl+s
wait_for 'the same camera after Ctrl+S' status_equals "$normal_status"
xdotool mousemove --window "$window" 660 583 click 1
wait_for 'expanded status' status_contains ' | Expanded | '
xdotool key Escape
wait_for 'the collapsed status bar' status_equals "$normal_status"

open_menu
xdotool key --delay 150 space Escape
wait_for 'the unchanged view after cancel' status_equals "$normal_status"

open_menu
# At 800x600 the first page has twelve rows and a pager. The chart and
# relief master switches precede Chart areas. Apply is below the pager.
xdotool mousemove --window "$window" 622 144 click 1
sleep 0.15
xdotool mousemove --window "$window" 734 533 click 1
wait_for 'the applied layer filter' status_contains ' | Layers relief, contours,'
filtered_status=$(read_status)

# Rotation acknowledges that the viewer processed the previous key even when
# the layer state did not change. Test each former shortcut independently.
for key in {0..6} shift+{1..6}; do
    xdotool key "$key" e
    wait_for "the same layer filter after $key" status_equals "$filtered_status | Rotation 15° | Tilt 0°"
    xdotool key q
    wait_for 'the original orientation' status_equals "$filtered_status"
done

# The on-screen indicator reopens filtering while touch crosshair remains active.
xdotool mousemove --window "$window" 699 22 click 1
wait_for_menu
# The footer focus order is Show all, Cancel, Apply.
xdotool key --delay 150 End shift+Tab shift+Tab Return End Return
wait_for 'all layers restored' status_equals "$normal_status"

# Each top-level switch is independent. The first operation hides nautical
# content, the next hides terrain, then only the chart comes back.
open_menu
xdotool key --delay 100 Home space End Return
wait_for 'terrain without nautical charts' status_contains ' | Layers relief, coastline,'
open_menu
xdotool key --delay 100 Home Down space End Return
wait_for 'both layers hidden' status_contains ' | Layers coastline,'
open_menu
xdotool key --delay 100 Home space End Return
wait_for 'nautical charts without terrain' status_contains ' | Layers areas, contours,'

close_plotter() {
    xdotool key Escape
    deadline=$((SECONDS + 10))
    while kill -0 "$plotter_pid" 2>/dev/null; do
        if (( SECONDS >= deadline )); then
            printf 'Chartplotter did not close after Escape.\n' >&2
            exit 1
        fi
        sleep 0.05
    done
    wait "$plotter_pid"
    plotter_pid=
}
close_plotter

# Start with only NOAA ENC selected. A cached chart is not required to edit
# any of the provider rows, including the separate NOAA imagery switch.
log="$work/noaa.log"
"$plotter" --skip-setup --offline --chart-provider noaa --view=-74.03,40.68,-73.99,40.72 \
    --size 800x600 --cache-dir "$work/cache" > "$work/noaa.log" 2>&1 &
plotter_pid=$!
window=$(timeout 10s xdotool search --sync --limit 1 --onlyvisible --name '^BBN Chartplotter')
xdotool windowfocus --sync "$window"
wait_for 'the NOAA-only view' status_contains ' m/px'
open_menu
# First two rows are the nautical and relief switches. Toggle NOAA ENC off
# and USACE on, then enable the online overlay without enabling NOAA ENC.
xdotool key --delay 120 Home Down Down space Down space End Return
wait_for 'inland alone' status_contains ' | Providers usace'
open_menu
xdotool mousemove --window "$window" 622 360 click 1
sleep 0.15
xdotool mousemove --window "$window" 734 533 click 1
wait_for 'inland and NOAA tiles' status_contains ' | Providers usace, noaa-tiles'
open_menu
xdotool key --delay 120 Home space End Return
wait_for 'the master switch preserving provider selections' status_contains ' | Layers relief, coastline,'
status_contains ' | Providers usace, noaa-tiles'
open_menu
xdotool key --delay 120 End shift+Tab shift+Tab Return End Return
wait_for 'all chart providers' status_contains ' | Providers noaa, usace, elwis, brasil, peru, openseamap, noaa-tiles'
open_menu
# Brazil and Peru are consecutive but independent rows.
xdotool key --delay 120 Home Down Down Down Down Down space End Return
wait_for 'Peru without Brazil' status_contains ' | Providers noaa, usace, elwis, peru, openseamap, noaa-tiles'
close_plotter

# Man overboard without a position feed. The key starts the clock and a click sets
# the mark, which outlives a killed viewer and holds off the Esc that would close it.
log="$work/overboard.log"
mark="$work/cache/man-overboard"
start_plotter() {
    "$plotter" --skip-setup --offline --basemap-only --no-basemap --view=-10,40,10,55 \
        --size 800x600 --cache-dir "$work/cache" > "$log" 2>&1 &
    plotter_pid=$!
    window=$(timeout 10s xdotool search --sync --limit 1 --onlyvisible --name '^BBN Chartplotter')
    xdotool windowfocus --sync "$window"
    wait_for 'a settled view' settled_view
}
# Something in the way of the file stands for a full disk, which gets another chance.
mkdir -p "$mark/obstacle"
start_plotter
xdotool key ctrl+space
wait_for 'a mark without a position' grep -q '^Man overboard | .* UTC | no position$' "$log"
xdotool mousemove --window "$window" 300 200 click 1
wait_for 'a mark on the chart' grep -Eq '^Man overboard \| .* UTC \| [0-9]+°[0-9.]+′N  [0-9]+°[0-9.]+′W$' "$log"
xdotool key --delay 150 Escape Escape ctrl+s
wait_for 'a viewer that stays open' status_equals 'Viewer status | Hidden'
rm -r "$mark"
wait_for 'the retried mark' test -f "$mark"
cp "$mark" "$work/marked"
kill -KILL "$plotter_pid"
wait "$plotter_pid" 2>/dev/null || true
log="$work/overboard-restart.log"
start_plotter
cmp "$mark" "$work/marked"
xdotool key --delay 150 Escape Return
wait_for 'the end of the mark' grep -qx 'Man overboard | ended' "$log"
wait_for 'the removed mark' test ! -e "$mark"
close_plotter

if grep -Eq 'Validation Error|VUID-[^ ]+|SYNC-HAZARD' "$work/"*.log; then
    exit 1
fi
printf '%s\n' 'Layer menu mouse controls, keyboard cancel and restore, independent providers, chart and terrain switches, removed number shortcuts and a man overboard mark passed.'
