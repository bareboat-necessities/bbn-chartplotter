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

check_completed() {
    local log=$1
    grep -Fq 'Cached relief meshes ready: 3/3' "$log"
    for tile in 8/41/99 10/309/378 10/310/378; do
        test "$(grep -Ec "^\[[1-3]/3\] relief $tile([[:space:]]|$)" "$log")" -eq 1
    done
    if grep -Eq '^Preprocessing |Presented [0-9]+ frame' "$log"; then
        printf '%s\n' 'Relief-only preparation built or displayed a 2D chart.' >&2
        return 1
    fi
    test ! -e "$cache/dataset-generations"
    test ! -e "$cache/features.sqlite"
    test ! -e "$cache/meshes"
    test ! -e "$cache/portrayal"
}

"$fixture" --write-cached-relief "$cache"
find "$cache/relief-v1" -type f -print0 | sort -z | xargs -0 sha256sum > "$work/raw.sha256"
prepare_relief > "$work/cold.log" 2>&1
check_completed "$work/cold.log"
mapfile -d '' -t meshes < <(find "$cache/relief-mesh-v7" -type f -name '*.mesh' -print0)
test "${#meshes[@]}" -eq 3
mkdir "$work/prepared"
for mesh in "${meshes[@]}"; do
    test -s "$mesh"
    ln "$mesh" "$work/prepared/$(basename "$mesh")"
done

# The area-free offline relief command follows the same batch path.
headless_offline "$plotter" --prepare-relief --offline --prepare-jobs 2 --relief-providers etopo --cache-dir "$cache" \
    > "$work/warm.log" 2>&1
check_completed "$work/warm.log"
headless_offline "$fixture" --check-cached-relief "$cache" > "$work/view-cache.log" 2>&1
test "$(find "$cache/relief-mesh-v7" -type f -name '*.mesh' | wc -l)" -eq 3
for mesh in "${meshes[@]}"; do
    test "$mesh" -ef "$work/prepared/$(basename "$mesh")"
done
sha256sum --check --status "$work/raw.sha256"

# Prewarm an isolated ETOPO crop through the viewer's normalized store.
heightfields="$work/heightfields"
mkdir -p "$heightfields/relief-v1/etopo/10/310"
cp "$cache/relief-v1/etopo/10/310/378.nc" "$heightfields/relief-v1/etopo/10/310/378.nc"
headless_offline "$plotter" --prepare-cached-relief --offline --prepare-jobs 2 --cache-dir "$heightfields" \
    > "$work/heightfield-cold.log" 2>&1
grep -Fq 'relief 10/310/378 normalized heightfield' "$work/heightfield-cold.log"
grep -Fq 'Cached regional heightfields ready: 1' "$work/heightfield-cold.log"
test -z "$(find "$heightfields" -name '*.mesh' -print -quit)"
sha256sum "$heightfields/normalized-terrain-v1/world.sqlite3" > "$work/heightfield.sha256"
headless_offline "$plotter" --prepare-relief --offline --prepare-jobs 2 --cache-dir "$heightfields" \
    > "$work/heightfield-warm.log" 2>&1
grep -Fq 'relief 10/310/378 cached heightfield' "$work/heightfield-warm.log"
sha256sum --check --status "$work/heightfield.sha256"

# A scoped offline pass can use cached terrain alone, with or without an ENC catalogue.
scoped=(--prepare-relief --offline --size 640x400 --view=-71.41,42.31,-70.95,42.53 --prepare-jobs 2)
headless_offline "$plotter" "${scoped[@]}" --cache-dir "$heightfields" > "$work/heightfield-scoped.log" 2>&1
grep -Fq '| normalized heightfields 1' "$work/heightfield-scoped.log"
test -z "$(find "$heightfields" -name '*.mesh' -print -quit)"
headless_offline "$plotter" "${scoped[@]}" --cache-dir "$cache" > "$work/scoped.log" 2>&1
grep -Fq 'Prepared 2 relief tile(s)' "$work/scoped.log"
mkdir -p "$cache/noaa"
printf 'NOAA-ENC-COVERAGE-1 1\nUS4GAPAA 2 2 4 4\n' > "$cache/noaa/catalog-v1.txt"
headless_offline "$plotter" "${scoped[@]}" --chart-provider noaa --cache-dir "$cache" > "$work/catalogue.log" 2>&1
grep -Fq 'Prepared 2 relief tile(s)' "$work/catalogue.log"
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
normalized="$empty_cache/normalized-terrain-v1/world.sqlite3"
test -s "$normalized"
sha256sum "$normalized" > "$work/normalized.sha256"
headless_offline "$plotter" "${scoped[@]}" --cache-dir "$empty_cache" > "$work/reopen-terrain.log" 2>&1
grep -Fq 'World draft relief available' "$work/reopen-terrain.log"
sha256sum --check --status "$work/normalized.sha256"
if headless_offline "$plotter" "${scoped[@]}" --relief-providers none --cache-dir "$work/no-sources" \
        > "$work/missing-terrain.log" 2>&1; then
    printf '%s\n' 'Scoped relief accepted an area without enabled terrain or charts.' >&2
    exit 1
fi
grep -Fq 'Relief unavailable for the preparation area' "$work/missing-terrain.log"
headless_offline "$plotter" --prepare-cached-relief --cache-dir "$empty_cache" > "$work/empty.log" 2>&1
grep -Fq 'Cached relief meshes ready: 0/0' "$work/empty.log"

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

printf '%s\n' 'Corrupt cached relief raster' > "$cache/relief-v1/etopo/10/309/379.tif"
if prepare_relief > "$work/failure.log" 2>&1; then
    printf '%s\n' 'Relief preparation accepted a corrupt cached raster.' >&2
    exit 1
fi
grep -Eq '^\[[1-4]/4\] relief 10/309/379 failed' "$work/failure.log"
grep -Fq 'Cached relief meshes ready: 3/4' "$work/failure.log"
for mesh in "${meshes[@]}"; do
    test "$mesh" -ef "$work/prepared/$(basename "$mesh")"
done
