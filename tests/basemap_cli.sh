#!/usr/bin/env bash
set -euo pipefail

plotter=$1
fixture=$2
mode=${3:-headless}
work=$(mktemp -d)
viewer=
cleanup() {
    if [[ -n $viewer ]]; then
        kill "$viewer" 2>/dev/null || true
        wait "$viewer" 2>/dev/null || true
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT
cache=$work/cache
export HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 ALL_PROXY=http://127.0.0.1:1
export NO_PROXY= no_proxy=

if [[ "$mode" == headless ]]; then
    unset DISPLAY WAYLAND_DISPLAY
fi

status=$("$plotter" --basemap-status --cache-dir "$cache")
grep -F 'low | source missing | prepared missing' <<<"$status"
[[ $(grep -c ' | source missing | prepared missing' <<<"$status") == 4 ]]
if "$plotter" --install-basemap invalid --offline --cache-dir "$cache" >"$work/unsupported.log" 2>&1; then
    exit 1
fi
grep -F 'requires low, medium, high, full or all' "$work/unsupported.log"
"$plotter" --offline --prepare-basemap --cache-dir "$cache" | grep -F 'No basemap sources installed'
install_result=0
"$plotter" --install-basemap all --offline --cache-dir "$cache" >"$work/missing.log" 2>&1 || install_result=$?
missing_message='chartplotter: No cached OSM basemap catalogue is available offline'
if ((install_result != 1)) || ! grep -Fxq "$missing_message" "$work/missing.log"; then
    cat "$work/missing.log" >&2
    echo "Installing missing offline basemaps returned unexpected status $install_result" >&2
    exit 1
fi

"$fixture" --write-fixture "$work/shapefiles"
PROJ_DATA="$work/missing-proj-data" \
    "$plotter" --offline --import-basemap "$work/shapefiles" --cache-dir "$cache" --prepare-jobs 2 >"$work/cold.log" 2>&1 || {
    cat "$work/cold.log" >&2
    exit 1
}
if grep -Eiq 'cannot find proj\.db|unable to open database file' "$work/cold.log"; then
    cat "$work/cold.log" >&2
    exit 1
fi
grep -F 'low | preparing meshes' "$work/cold.log"
grep -F 'low | syncing and publishing mesh database' "$work/cold.log"
grep -F 'resolution low | built' "$work/cold.log"
"$plotter" --basemap-status --cache-dir "$cache" | grep -F 'low | source local-'
"$plotter" --install-basemap low --offline --cache-dir "$cache" --prepare-jobs 2 >"$work/warm.log" 2>&1
grep -F 'resolution low | reused' "$work/warm.log"
if grep -E 'downloading archive|extracting archive|preparing meshes' "$work/warm.log"; then
    echo "Reinstalling a prepared in-date basemap started expensive work" >&2
    exit 1
fi
"$plotter" --offline --prepare-cached --cache-dir "$cache" --prepare-jobs 2     | grep -F 'resolution low | reused'
"$plotter" --prune-cache --cache-dir "$cache"
"$plotter" --offline --prepare-basemap --cache-dir "$cache" | grep -F 'resolution low | reused'

if [[ "$mode" == visual ]]; then
    view=(--offline --basemap-only --no-relief --cache-dir "$cache"
          --view=-10,-8,10,8 --size 640x400 --frames 2 --profile)
    "$plotter" "${view[@]}" --snapshot "$work/osm.png" 2>&1         | tee "$work/osm.log"
    "$plotter" "${view[@]}" --no-basemap --snapshot "$work/natural-earth.png" 2>&1         | tee "$work/natural-earth.log"
    test -s "$work/osm.png"
    test -s "$work/natural-earth.png"
    grep -E 'Basemap runtime \| resolution low .*compressed frames read [1-9]' "$work/osm.log"
    grep -F 'Basemap runtime | resolution natural-earth' "$work/natural-earth.log"
    comparison=0
    cmp -s "$work/osm.png" "$work/natural-earth.png" || comparison=$?
    if ((comparison == 0)); then
        echo "The synthetic OSM basemap was invisible" >&2
        exit 1
    elif ((comparison != 1)); then
        echo "Could not compare the Vulkan snapshots (cmp status $comparison)" >&2
        exit 1
    fi

    # Simulate a restart after source installation but before preparation.
    # The network proxy stays blocked. F9 reports the actual presented pages
    # without moving the camera or triggering a reload.
    for level in medium high full; do
        for file in "$work"/shapefiles/basemap_low.*; do
            cp "$file" "$work/shapefiles/basemap_$level.${file##*.}"
        done
    done
    "$plotter" --offline --import-basemap "$work/shapefiles" --cache-dir "$cache" --prepare-jobs 1
    rm -f "$cache"/basemap/prepared/*/mesh.sqlite
    "$plotter" --skip-setup --basemap-only --no-relief --cache-dir "$cache" --prepare-jobs 1 --profile \
        --view=0.098,0.098,0.102,0.102 --size 640x400 > "$work/live.log" 2>&1 &
    viewer=$!
    window=$(timeout 10s xdotool search --sync --limit 1 --onlyvisible --name '^BBN Chartplotter')
    xdotool windowfocus --sync "$window"
    deadline=$((SECONDS + 15))
    until grep -Eq 'Basemap runtime \| resolution full .*presented pages [1-9]' "$work/live.log"; do
        if ((SECONDS >= deadline)) || ! kill -0 "$viewer" 2>/dev/null; then
            cat "$work/live.log" >&2
            exit 1
        fi
        xdotool key F9
        sleep 0.2
    done
    xdotool key Escape
    wait "$viewer"
    viewer=
    cat "$work/live.log"
fi
