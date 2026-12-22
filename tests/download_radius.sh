#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?pass the chartplotter executable}")
cache=${2:?pass an empty cache for the live Boston download}
work=$(mktemp -d)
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

headless() {
    env -u DISPLAY -u WAYLAND_DISPLAY SDL_VIDEODRIVER=unavailable "$@"
}

cached_download() {
    headless env HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 \
        ALL_PROXY=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1 NO_PROXY= no_proxy= \
        "$plotter" --offline --chart-provider noaa --no-relief "$@"
}

assert_download_only() {
    local directory=$1 log=$2
    if grep -Eq '^Preprocessing |Presented [0-9]+ frame' "$log"; then
        printf '%s\n' 'The download-only command prepared or displayed a chart.' >&2
        return 1
    fi
    test ! -e "$directory/portrayal"
    test ! -e "$directory/features.sqlite"
    test ! -e "$directory/dataset-generations"
    test ! -e "$directory/relief-v1"
    test -z "$(find "$directory" -type f -name '*.mesh' -print -quit)"
}

# Download the real Boston cell used by the rest of the package smoke test.
# Include a chart just inside the bounding box but outside the circle.
mkdir -p "$cache"
test -z "$(find "$cache" -mindepth 1 -maxdepth 1 -print -quit)"
mkdir -p "$cache/noaa"
printf '%s\n' 'NOAA-ENC-COVERAGE-1 3' \
    'US5BOSCD -71.10 42.30 -70.90 42.45' \
    'US5CRNER -71.019 42.365 -71.0185 42.366' \
    'US5OTHER -122.60 37.70 -122.30 37.95' > "$cache/noaa/catalog-v1.txt"
headless "$plotter" --download-radius=-71.04,42.35,1 --chart-provider noaa --no-relief \
    --cache-dir "$cache" > "$work/download.log" 2>&1
test -s "$cache/noaa/US5BOSCD.zip"
test ! -e "$cache/noaa/US5CRNER.zip"
test ! -e "$cache/noaa/US5OTHER.zip"
grep -Fq 'Charts [1/1] US5BOSCD' "$work/download.log"
grep -Fq 'Cache downloads complete' "$work/download.log"
assert_download_only "$cache" "$work/download.log"

# Check that the same command can verify an already downloaded chart without a
# connection, and leaves the archive intact.
cp "$cache/noaa/US5BOSCD.zip" "$work/downloaded.zip"
cached_download --download-radius=-71.04,42.35,1 --cache-dir "$cache" > "$work/cached.log" 2>&1
grep -Fq 'Charts [1/1] US5BOSCD' "$work/cached.log"
grep -Fq 'Cached sources checked' "$work/cached.log"
cmp "$cache/noaa/US5BOSCD.zip" "$work/downloaded.zip"
assert_download_only "$cache" "$work/cached.log"

# Advertise the same archive on the other side of the date line from the center.
seam="$work/seam"
mkdir -p "$seam/noaa"
cp "$work/downloaded.zip" "$seam/noaa/US5BOSCD.zip"
printf '%s\n' 'NOAA-ENC-COVERAGE-1 2' \
    'US5BOSCD -179.99 0.99 -179.97 1.01' \
    'US5OTHER 178.50 0.99 178.60 1.01' > "$seam/noaa/catalog-v1.txt"
cached_download --download-radius=179.99,1,3 --cache-dir "$seam" > "$work/seam.log" 2>&1
grep -Fq 'Charts [1/1] US5BOSCD' "$work/seam.log"
grep -Fq 'Cached sources checked' "$work/seam.log"
if grep -Fq 'US5OTHER' "$work/seam.log"; then
    printf '%s\n' 'The radius included the distant chart.' >&2
    exit 1
fi
assert_download_only "$seam" "$work/seam.log"

# Exercise a whole-catalogue run with one real download and several
# coverage records. Withdrawals, holes and duplicate polygons are not jobs.
usa="$work/USA cache"
mkdir -p "$usa/noaa"
cat > "$usa/noaa/catalog-v1.txt" <<'CATALOG'
NOAA-ENC-COVERAGE-2 4
US5BOSCD -71.10 42.30 -70.90 42.45 "2" "" "completed" 20000 0 -
US5BOSCD 179 51 181 52 "2" "" "completed" 20000 0 -
US1OLD01 143 11 147 16 "2" "" "withdrawn" 800000 0 -
US5HOLE1 -72 41 -71 43 "2" "" "completed" 20000 1 -
CATALOG
# Resume a national import without fetching hundreds of MB in every CI job.
python3 - "$work/downloaded.zip" "$usa/noaa/All_ENCs.incoming" <<'PYTHON'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as source, zipfile.ZipFile(sys.argv[2], "w") as national:
    for name in source.namelist():
        if name.startswith("ENC_ROOT/US5BOSCD/") and not name.endswith("/"):
            national.writestr(name, source.read(name))
    national.writestr("ENC_ROOT/USERAGREEMENT.TXT", b"fixture agreement")
    national.writestr("ENC_ROOT/US1OLD01/US1OLD01.000", b"withdrawn")
    national.writestr("ENC_ROOT/US5BOSCD/EXTRA.TXT", b"supporting text")
    national.writestr("ENC_ROOT/US5BOSCD/US5BOSCD.999", b"update")
PYTHON
# Repair a truncated alias, even when there is no refresh request.
printf 'truncated' > "$usa/noaa/US5BOSCD.zip"
headless "$plotter" --cache-dir "$usa" --download-noaa-usa --catalogue-max-age 0 > "$work/usa.log" 2>&1
grep -Fq 'NOAA USA [1/1] US5BOSCD: downloaded' "$work/usa.log"
test ! -e "$usa/noaa/All_ENCs.incoming"
test "$(cat "$usa/noaa/USERAGREEMENT.TXT")" = "fixture agreement"
test ! -e "$usa/noaa/US1OLD01.zip"
python3 - "$usa/noaa/US5BOSCD.zip" <<'PYTHON'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as cell:
    assert cell.read("ENC_ROOT/US5BOSCD/EXTRA.TXT") == b"supporting text"
    assert cell.read("ENC_ROOT/US5BOSCD/US5BOSCD.999") == b"update"
PYTHON
assert_download_only "$usa" "$work/usa.log"
headless "$plotter" --cache-dir "$usa" --download-noaa-usa --offline > "$work/usa-check.log" 2>&1
grep -Fq 'NOAA USA [1/1] US5BOSCD: cached' "$work/usa-check.log"
sed -i 's/COVERAGE-2 4/COVERAGE-2 5/' "$usa/noaa/catalog-v1.txt"
printf '%s\n' 'US1WEST1 170 51 193 57 "1" "" "completed" 800000 0 -' >> "$usa/noaa/catalog-v1.txt"
if headless "$plotter" --cache-dir "$usa" --download-noaa-usa --offline > "$work/usa-missing.log" 2>&1; then
    exit 1
fi
grep -Fq 'US1WEST1: archive not cached' "$work/usa-missing.log"
grep -Fq 'NOAA USA [2/2] US5BOSCD: cached' "$work/usa-missing.log"
assert_download_only "$usa" "$work/usa-missing.log"

# Leave the package workflow with its usual single-cell Boston catalogue.
printf '%s\n' 'NOAA-ENC-COVERAGE-1 1' \
    'US5BOSCD -71.10 42.30 -70.90 42.45' > "$cache/noaa/catalog-v1.txt"
