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
    headless_offline "$plotter" --prepare-cached-relief --offline --prepare-jobs 2 --cache-dir "$cache"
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
headless_offline "$plotter" --prepare-relief --offline --prepare-jobs 2 --cache-dir "$cache" \
    > "$work/warm.log" 2>&1
check_completed "$work/warm.log"
headless_offline "$fixture" --check-cached-relief "$cache" > "$work/view-cache.log" 2>&1
test "$(find "$cache/relief-mesh-v7" -type f -name '*.mesh' | wc -l)" -eq 3
for mesh in "${meshes[@]}"; do
    test "$mesh" -ef "$work/prepared/$(basename "$mesh")"
done
sha256sum --check --status "$work/raw.sha256"

empty_cache="$work/empty-cache"
headless_offline "$plotter" --prepare-cached-relief --cache-dir "$empty_cache" > "$work/empty.log" 2>&1
grep -Fq 'Cached relief meshes ready: 0/0' "$work/empty.log"

headless_offline "$plotter" --prepare-cached --offline --prepare-jobs 8 --profile --cache-dir "$empty_cache" \
    > "$work/explicit-workers.log" 2>&1
grep -Fxq 'Preparation workers: 8' "$work/explicit-workers.log"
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
