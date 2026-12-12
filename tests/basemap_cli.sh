#!/usr/bin/env bash
set -euo pipefail

plotter=$1
fixture=$2
mode=${3:-headless}
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cache=$work/cache
export HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 ALL_PROXY=http://127.0.0.1:1
export NO_PROXY= no_proxy=

if [[ "$mode" == headless ]]; then
    unset DISPLAY WAYLAND_DISPLAY
fi

"$plotter" --basemap-status --cache-dir "$cache" | grep -F 'crude | source missing | prepared missing'
"$plotter" --offline --prepare-basemap --cache-dir "$cache" | grep -F 'No basemap sources installed'
install_result=0
"$plotter" --install-basemap all --offline --cache-dir "$cache" >"$work/missing.log" 2>&1 || install_result=$?
missing_message='chartplotter: No cached OSM basemap catalogue is available offline'
if ((install_result != 1)) || [[ $(<"$work/missing.log") != "$missing_message" ]]; then
    cat "$work/missing.log" >&2
    echo "Installing missing offline basemaps returned unexpected status $install_result" >&2
    exit 1
fi

"$fixture" --write-fixture "$work/shapefiles"
"$plotter" --offline --import-basemap "$work/shapefiles" --cache-dir "$cache" --prepare-jobs 2     | grep -F 'resolution crude | built'
"$plotter" --basemap-status --cache-dir "$cache" | grep -F 'crude | source local-'
"$plotter" --install-basemap crude --offline --cache-dir "$cache" --prepare-jobs 2     | grep -F 'resolution crude | reused'
"$plotter" --offline --prepare-cached --cache-dir "$cache" --prepare-jobs 2     | grep -F 'resolution crude | reused'
"$plotter" --prune-cache --cache-dir "$cache"
"$plotter" --offline --prepare-basemap --cache-dir "$cache" | grep -F 'resolution crude | reused'

if [[ "$mode" == visual ]]; then
    view=(--offline --basemap-only --no-relief --cache-dir "$cache"
          --view=-10,-8,10,8 --size 640x400 --frames 2 --profile)
    "$plotter" "${view[@]}" --snapshot "$work/osm.png" 2>&1         | tee "$work/osm.log"
    "$plotter" "${view[@]}" --no-basemap --snapshot "$work/natural-earth.png" 2>&1         | tee "$work/natural-earth.log"
    test -s "$work/osm.png"
    test -s "$work/natural-earth.png"
    grep -E 'Basemap runtime \| resolution crude .*compressed frames read [1-9]' "$work/osm.log"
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
fi
