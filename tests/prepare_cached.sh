#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?pass the chartplotter executable}")
seed=$(realpath "${2:?pass a cache with US5BOSCD.zip and the IHO catalogue}")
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

mkdir -p "$cache/noaa" "$cache/portrayal"
cp "$seed/noaa/US5BOSCD.zip" "$cache/noaa/"
cp -a "$seed/portrayal/." "$cache/portrayal/"

prepare_cached() {
    env -u DISPLAY -u WAYLAND_DISPLAY SDL_VIDEODRIVER=unavailable \
        HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 \
        ALL_PROXY=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1 \
        NO_PROXY= no_proxy= \
        "$plotter" --prepare-cached --prepare-jobs 2 --cache-dir "$cache" "$@"
}

if "$plotter" --prepare-cell-list "$work/missing.txt" > "$work/standalone.log" 2>&1; then
    exit 1
fi
grep -Fq -- "--prepare-cell-list requires --prepare-cached" "$work/standalone.log"
printf '%s\n' US5BOSCD US9BAD99 > "$work/selection"
if prepare_cached --prepare-cell-list "$work/selection" > "$work/missing.log" 2>&1; then
    exit 1
fi
grep -Fq 'Missing cached ENC cell: US9BAD99' "$work/missing.log"
printf '%s\n' US5BOSCD > "$work/selection"
prepare_cached --prepare-cell-list "$work/selection" --profile > "$work/cold.log" 2>&1
grep -Eq '^Preparation workers: [12]$' "$work/cold.log"
grep -Fq 'Cached preparation budget:' "$work/cold.log"
grep -Fq '0 serial retries in' "$work/cold.log"
grep -Fq 'Preprocessing US5BOSCD.000' "$work/cold.log"
grep -Fxq '[1/1] US5BOSCD ready' "$work/cold.log"
grep -Fq 'Cached ENC meshes ready: 1/1' "$work/cold.log"
test ! -e "$cache/noaa/catalog-v1.txt"
mapfile -d '' -t meshes < <(find "$cache/dataset-generations" -type f -name '*.mesh' -print0)
test "${#meshes[@]}" -eq 1
mesh=${meshes[0]}
ln "$mesh" "$work/prepared.mesh"

# An installed generation retains its immutable source after losing the download alias.
mv "$cache/noaa/US5BOSCD.zip" "$work/"
prepare_cached --offline > "$work/warm.log" 2>&1
grep -Fq 'Cached ENC meshes ready: 1/1' "$work/warm.log"
if grep -q '^Preprocessing ' "$work/warm.log"; then
    printf '%s\n' 'The offline cache sweep rebuilt an existing mesh.' >&2
    exit 1
fi
test "$mesh" -ef "$work/prepared.mesh"

"$plotter" --offline --portrayal native --no-relief --cell US5BOSCD \
    --cache-dir "$cache" --size 640x400 --view=-71.023,42.340,-71.011,42.351 \
    --snapshot "$work/installed.png" > "$work/view.log" 2>&1
grep -Fq 'Ready with 1 ENC cell(s)' "$work/view.log"
test -s "$work/installed.png"
if grep -Eq '^Preprocessing |Validation Error|VUID-[^ ]+|SYNC-HAZARD' "$work/view.log"; then
    exit 1
fi
test "$mesh" -ef "$work/prepared.mesh"

printf '%s\n' 'Corrupt cached archive' > "$cache/noaa/US5BAD01.zip"
if prepare_cached --offline > "$work/failure.log" 2>&1; then
    printf '%s\n' 'Cache preparation accepted a corrupt NOAA archive.' >&2
    exit 1
fi
grep -Fq 'US5BAD01' "$work/failure.log"
grep -Fq 'Cached ENC meshes ready: 1/2' "$work/failure.log"
test "$mesh" -ef "$work/prepared.mesh"

# Corrupt a zstd tile frame while leaving the mesh directory intact.
rm "$cache/noaa/US5BAD01.zip"
frame=$(LC_ALL=C grep -aobm 1 -F $'\x28\xb5\x2f\xfd' "$mesh")
printf '\0' | dd of="$mesh" bs=1 seek="${frame%%:*}" conv=notrunc status=none
prepare_cached --offline > "$work/repair.log" 2>&1
grep -Fq 'ENC render cache frame checksum mismatch' "$work/repair.log"
grep -Fq 'Preprocessing US5BOSCD.000' "$work/repair.log"
grep -Fq 'Cached ENC meshes ready: 1/1' "$work/repair.log"
test -s "$mesh"
test ! "$mesh" -ef "$work/prepared.mesh"

# Prepare the exact options a viewer can later request.
safety_profile=(--safety-depth 8 --safety-contour 10 --shallow-contour 2 --deep-contour 30 --depth-shades 4)
prepare_cached --offline "${safety_profile[@]}" > "$work/custom-cold.log" 2>&1
if [[ -s "$cache/features.sqlite" ]]; then
    grep -Fxq 'Preparing safety portrayal for US5BOSCD.000' "$work/custom-cold.log"
else
    grep -Fxq 'Preprocessing US5BOSCD.000' "$work/custom-cold.log"
fi
grep -Fq 'Cached ENC meshes ready: 1/1' "$work/custom-cold.log"
"$plotter" --prepare-only --offline --cell US5BOSCD --cache-dir "$cache" \
    "${safety_profile[@]}" > "$work/custom-warm.log" 2>&1
grep -Fq 'Ready with 1 ENC cell(s)' "$work/custom-warm.log"
if grep -Eq '^Preprocessing |^Preparing safety portrayal' "$work/custom-warm.log"; then
    printf '%s\n' 'Opening the prepared custom safety profile rebuilt its mesh.' >&2
    exit 1
fi
