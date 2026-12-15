#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?usage: layer_menu_cli.sh PLOTTER}")
work=$(mktemp -d)
plotter_pid=
window=
cleanup() {
    local status=$?
    if (( status != 0 )); then
        [[ -z "$window" ]] || xdotool getwindowname "$window" >&2 || true
        cat "$work/plotter.log" >&2
    fi
    if [[ -n "$plotter_pid" ]]; then
        kill "$plotter_pid" 2>/dev/null || true
        wait "$plotter_pid" 2>/dev/null || true
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT

title_contains() {
    local title
    title=$(xdotool getwindowname "$window") && [[ "$title" == *"$1"* ]]
}

title_equals() {
    local title
    title=$(xdotool getwindowname "$window") && [[ "$title" == "$1" ]]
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
    wait_for 'the layer menu' title_contains ' | Layers menu'
    # The window title changes just before Vulkan presents the controls.
    sleep 0.15
}

open_menu() {
    xdotool key shift+l
    wait_for_menu
}

"$plotter" --offline --basemap-only --no-basemap --view=-10,40,10,55 \
    --touch-crosshair --size 800x600 --cache-dir "$work/cache" > "$work/plotter.log" 2>&1 &
plotter_pid=$!
window=$(timeout 10s xdotool search --sync --limit 1 --onlyvisible --name '^BBN Chartplotter')
xdotool windowfocus --sync "$window"
wait_for 'the starting view' title_contains ' m/px'
normal_title=$(xdotool getwindowname "$window")

open_menu
xdotool key --delay 150 space Escape
wait_for 'the unchanged view after cancel' title_equals "$normal_title"

open_menu
# At 800x600 the first page has twelve rows and a pager. The chart and
# relief master switches precede Chart areas. Apply is below the pager.
xdotool mousemove --window "$window" 622 144 click 1
sleep 0.15
xdotool mousemove --window "$window" 734 533 click 1
wait_for 'the applied layer filter' title_contains ' | Layers relief, contours,'
filtered_title=$(xdotool getwindowname "$window")

# Rotation acknowledges that the viewer processed the previous key even when
# the layer state did not change. Test each former shortcut independently.
for key in {0..6} shift+{1..6}; do
    xdotool key "$key" e
    wait_for "the same layer filter after $key" title_equals "$filtered_title | Rotation 15° | Tilt 0°"
    xdotool key q
    wait_for 'the original orientation' title_equals "$filtered_title"
done

# The on-screen indicator reopens filtering while touch crosshair remains active.
xdotool mousemove --window "$window" 699 22 click 1
wait_for_menu
# The footer focus order is Show all, Cancel, Apply.
xdotool key --delay 150 End shift+Tab shift+Tab Return End Return
wait_for 'all layers restored' title_equals "$normal_title"

# Each top-level switch is independent. The first operation hides nautical
# content, the next hides terrain, then only the chart comes back.
open_menu
xdotool key --delay 100 Home space End Return
wait_for 'terrain without nautical charts' title_contains ' | Layers relief, coastline,'
open_menu
xdotool key --delay 100 Home Down space End Return
wait_for 'both layers hidden' title_contains ' | Layers coastline,'
open_menu
xdotool key --delay 100 Home space End Return
wait_for 'nautical charts without terrain' title_contains ' | Layers areas, contours,'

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
"$plotter" --offline --chart-provider noaa --view=-74.03,40.68,-73.99,40.72 \
    --size 800x600 --cache-dir "$work/cache" >> "$work/plotter.log" 2>&1 &
plotter_pid=$!
window=$(timeout 10s xdotool search --sync --limit 1 --onlyvisible --name '^BBN Chartplotter')
xdotool windowfocus --sync "$window"
wait_for 'the NOAA-only view' title_contains ' m/px'
open_menu
# First two rows are the nautical and relief switches. Toggle NOAA ENC off
# and USACE on, then enable the online overlay without enabling NOAA ENC.
xdotool key --delay 120 Home Down Down space Down space End Return
wait_for 'inland alone' title_contains ' | Providers usace'
open_menu
xdotool mousemove --window "$window" 622 360 click 1
sleep 0.15
xdotool mousemove --window "$window" 734 533 click 1
wait_for 'inland and NOAA tiles' title_contains ' | Providers usace, noaa-tiles'
open_menu
xdotool key --delay 120 Home space End Return
wait_for 'the master switch preserving provider selections' title_contains ' | Layers relief, coastline,'
title_contains ' | Providers usace, noaa-tiles'
open_menu
xdotool key --delay 120 End shift+Tab shift+Tab Return End Return
wait_for 'all chart providers' title_contains ' | Providers noaa, usace, elwis, brasil, peru, openseamap, noaa-tiles'
open_menu
# Brazil and Peru are consecutive but independent rows.
xdotool key --delay 120 Home Down Down Down Down Down space End Return
wait_for 'Peru without Brazil' title_contains ' | Providers noaa, usace, elwis, peru, openseamap, noaa-tiles'
close_plotter

if grep -Eq 'Validation Error|VUID-[^ ]+|SYNC-HAZARD' "$work/plotter.log"; then
    exit 1
fi
printf '%s\n' 'Layer menu mouse controls, keyboard cancel and restore, independent providers, chart and terrain switches, and removed number shortcuts passed.'
