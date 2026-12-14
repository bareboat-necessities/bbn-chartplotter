#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?pass the chartplotter executable}")
fixture=$(realpath "${2:?pass the relief-tests executable}")
work=$(mktemp -d)
cache="$work/cache"
cleanup() {
    local status=$?
    if (( status != 0 )); then
        for log in "$work"/*.log; do
            [[ ! -f "$log" ]] || cat "$log" >&2
        done
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT

headless_offline() {
    env -u DISPLAY -u WAYLAND_DISPLAY SDL_VIDEODRIVER=unavailable \
        HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 \
        ALL_PROXY=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1 NO_PROXY= no_proxy= "$@"
}

prepare_relief() {
    headless_offline "$plotter" --prepare-cached-relief --offline --prepare-jobs 2 \
        --relief-providers etopo --cache-dir "$cache"
}

fingerprint() {
    python3 - "$1" <<'PY'
import hashlib
from pathlib import Path
import sqlite3
import sys

uri = Path(sys.argv[1]).resolve().as_uri() + "?mode=ro"
digest = hashlib.sha256()
with sqlite3.connect(uri, uri=True) as database:
    for row in database.execute("""
        SELECT generation, zoom, x, y, error, source, version, datum, resolution, uncertainty,
               datum_status, effective_resolution, samples
        FROM terrain_tiles ORDER BY generation, zoom, x, y
    """):
        digest.update(repr(row).encode("utf-8"))
print(digest.hexdigest())
PY
}

check_completed() {
    local log=$1 outcome=$2
    grep -Fq 'Cached regional terrain ready: 3/3' "$log"
    for tile in 8/41/99 10/309/378 10/310/378; do
        test "$(grep -Ec "^\[[1-3]/3\] relief $tile normalized terrain $outcome$" "$log")" -eq 1
    done
    if grep -Eq '^Preprocessing |Presented [0-9]+ frame' "$log"; then
        printf '%s\n' 'Relief-only preparation built or displayed a 2D chart.' >&2
        return 1
    fi
    test ! -e "$cache/dataset-generations"
    test ! -e "$cache/features.sqlite"
    test ! -e "$cache/meshes"
    test ! -e "$cache/portrayal"
    test -z "$(find "$cache" -type f -name '*.mesh' -print -quit)"
}

"$fixture" --write-cached-relief "$cache"
find "$cache/relief-v1" -type f -print0 | sort -z | xargs -0 sha256sum > "$work/raw.sha256"
prepare_relief > "$work/cold.log" 2>&1
check_completed "$work/cold.log" prepared
database="$cache/normalized-terrain-v3/world.sqlite3"
test -s "$database"
fingerprint "$database" > "$work/prepared.before"

# The area-free offline relief command reopens the same normalized tiles.
headless_offline "$plotter" --prepare-relief --offline --prepare-jobs 2 --relief-providers etopo --cache-dir "$cache" \
    > "$work/warm.log" 2>&1
check_completed "$work/warm.log" cached
fingerprint "$database" | cmp "$work/prepared.before"
sha256sum --check --status "$work/raw.sha256"

# An explicit list matching the download defaults must still exclude ETOPO.
headless_offline "$plotter" --prepare-cached-relief --offline --cache-dir "$cache" \
    --relief-providers gebco,noaa-crm,copernicus-30,copernicus-90 > "$work/filtered.log" 2>&1
grep -Fq 'Cached regional terrain ready: 0/0' "$work/filtered.log"
headless_offline "$plotter" --prepare-cached-relief --offline --cache-dir "$cache" > "$work/unfiltered.log" 2>&1
grep -Fq 'Cached regional terrain ready: 3/3' "$work/unfiltered.log"

# A scoped offline pass can use cached terrain alone, with or without an ENC catalogue.
scoped=(--prepare-relief --offline --size 640x400 --view=-71.41,42.31,-70.95,42.53 --prepare-jobs 2)
headless_offline "$plotter" "${scoped[@]}" --cache-dir "$cache" > "$work/scoped.log" 2>&1
grep -Eq 'Prepared [1-9][0-9]* relief tile\(s\) \| normalized heightfields [1-9][0-9]*' "$work/scoped.log"
mkdir -p "$cache/noaa"
printf 'NOAA-ENC-COVERAGE-1 1\nUS4GAPAA 2 2 4 4\n' > "$cache/noaa/catalog-v1.txt"
headless_offline "$plotter" "${scoped[@]}" --chart-provider noaa --cache-dir "$cache" > "$work/catalogue.log" 2>&1
grep -Eq 'Prepared [1-9][0-9]* relief tile\(s\) \| normalized heightfields [1-9][0-9]*' "$work/catalogue.log"
if headless_offline "$plotter" "${scoped[@]}" --cell US4GAPAA --cache-dir "$cache" > "$work/missing-cell.log" 2>&1; then
    printf '%s\n' 'Scoped relief accepted an unavailable explicitly requested ENC.' >&2
    exit 1
fi
printf 'Broken offline catalogue\n' > "$cache/noaa/catalog-v1.txt"
if headless_offline "$plotter" "${scoped[@]}" --chart-provider noaa --cache-dir "$cache" > "$work/catalogue-error.log" 2>&1; then
    printf '%s\n' 'Scoped relief accepted a corrupt chart catalogue.' >&2
    exit 1
fi
grep -Fq 'Cannot read the cached NOAA ENC catalog' "$work/catalogue-error.log"
rm "$cache/noaa/catalog-v1.txt"

empty_cache="$work/empty-cache"
headless_offline "$plotter" "${scoped[@]}" --cache-dir "$empty_cache" > "$work/packaged-terrain.log" 2>&1
grep -Fq 'World draft relief available' "$work/packaged-terrain.log"
normalized="$empty_cache/normalized-terrain-v3/world.sqlite3"
test -s "$normalized"
fingerprint "$normalized" > "$work/normalized.before"
headless_offline "$plotter" "${scoped[@]}" --cache-dir "$empty_cache" > "$work/reopen-terrain.log" 2>&1
grep -Fq 'World draft relief available' "$work/reopen-terrain.log"
fingerprint "$normalized" | cmp "$work/normalized.before"
if headless_offline "$plotter" "${scoped[@]}" --relief-providers none --cache-dir "$work/no-sources" \
        > "$work/missing-terrain.log" 2>&1; then
    printf '%s\n' 'Scoped relief accepted an area without enabled terrain or charts.' >&2
    exit 1
fi
grep -Fq 'Relief unavailable for the preparation area' "$work/missing-terrain.log"
headless_offline "$plotter" --prepare-cached-relief --cache-dir "$empty_cache" > "$work/empty.log" 2>&1
grep -Fq 'Cached regional terrain ready: 0/0' "$work/empty.log"

headless_offline "$plotter" --prepare-cached --offline --prepare-jobs 8 --profile --cache-dir "$empty_cache" \
    > "$work/explicit-workers.log" 2>&1
grep -Fxq 'Preparation workers: 8' "$work/explicit-workers.log"
grep -Fxq 'Preparation worker request | 8 explicit' "$work/explicit-workers.log"
grep -Fq 'Preparation utilization | 0/8 peak/total workers, 8 idle now | 0/0 finished/started jobs' \
    "$work/explicit-workers.log"
grep -Fq 'Cached ENC meshes ready: 0/0' "$work/explicit-workers.log"

denied="$empty_cache/relief-v1/etopo"
mkdir -p "$denied"
chmod 000 "$denied"
if [[ ! -r "$denied" ]]; then
    status=0
    headless_offline "$plotter" --prepare-cached-relief --cache-dir "$empty_cache" \
        > "$work/denied.log" 2>&1 || status=$?
    chmod 700 "$denied"
    test "$status" -ne 0
    grep -Fq 'Cannot scan cached relief rasters' "$work/denied.log"
else
    chmod 700 "$denied"
fi

fingerprint "$database" > "$work/before-failure"
printf '%s\n' 'Corrupt cached relief raster' > "$cache/relief-v1/etopo/10/309/379.tif"
if prepare_relief > "$work/failure.log" 2>&1; then
    printf '%s\n' 'Relief preparation accepted a corrupt cached raster.' >&2
    exit 1
fi
grep -Eq '^\[[1-4]/4\] relief 10/309/379 no readable cached source$' "$work/failure.log"
grep -Fq 'Cached regional terrain ready: 3/4' "$work/failure.log"
fingerprint "$database" | cmp "$work/before-failure"
test -z "$(find "$cache" -type f -name '*.mesh' -print -quit)"
sha256sum --check --status "$work/raw.sha256"
