#!/usr/bin/env bash
set -euo pipefail

if (($# != 2)); then
    printf 'Usage: %s CHARTPLOTTER EVIDENCE_DIR\n' "$0" >&2
    exit 2
fi

plotter=$1
query=$(dirname -- "$plotter")/chart-query
evidence=$2
test_dir=$(dirname -- "${BASH_SOURCE[0]}")
fixtures="$test_dir/../tools/fixtures/openseamap"
work_dir=$(mktemp -d)
trap 'rm -rf -- "$work_dir"' EXIT
mkdir -p -- "$evidence"
cp -- "$fixtures/sources.json" "$evidence/"
sha256sum -- "$plotter" "$query" > "$evidence/binaries.sha256"
timeout 120s "$plotter" --prepare-catalogue --cache-dir "$work_dir/shared" 2>&1 | tee "$evidence/catalogue.log"

offline=(env HTTP_PROXY=http://127.0.0.1:1 HTTPS_PROXY=http://127.0.0.1:1 ALL_PROXY=http://127.0.0.1:1
         http_proxy=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1
         NO_PROXY= no_proxy=)

while IFS='|' read -r name bounds accepted excluded longitude latitude source_id; do
    printf '\nChecking OpenSeaMap %s\n' "$name"
    source_file="$work_dir/$name.osm"
    gzip -dc -- "$fixtures/$name.osm.gz" > "$source_file"
    snapshot_sha=$(python3 - "$fixtures/sources.json" "$name" <<'PY'
import json
from pathlib import Path
import sys

manifest = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
case = next(case for case in manifest["cases"] if case["id"] == sys.argv[2])
print(case["sha256"])
PY
    )
    printf '%s  %s\n' "$snapshot_sha" "$source_file" | sha256sum --check -
    geometry=()
    if [[ "$name" == warnemuende ]]; then
        geometry=(--openseamap-water "$fixtures/$name-water.geojson" --openseamap-land "$fixtures/$name-land.geojson")
    else
        pbf="$source_file.pbf"
        osmium cat -o "$pbf" "$source_file"
        source_file=$pbf
    fi
    sha256sum -- "$source_file" > "$evidence/$name-source.sha256"

    cache="$work_dir/$name"
    mkdir -p -- "$cache"
    cp -a -- "$work_dir/shared/portrayal" "$cache/"
    database="$cache/selected-features.sqlite"
    chart_args=(--offline --chart-provider openseamap --cache-dir "$cache" --feature-db "$database" --prepare-jobs 2)
    "${offline[@]}" timeout 90s "$plotter" --offline --cache-dir "$cache" --import-openseamap "$source_file" \
        "${geometry[@]}" 2>&1 | tee "$evidence/$name-import.log"
    "${offline[@]}" timeout 150s "$plotter" "${chart_args[@]}" --prepare-cached --profile 2>&1 | \
        tee "$evidence/$name-cold.log"
    "${offline[@]}" "$query" "$database" search "$accepted" > "$evidence/$name-search.log"
    grep -F -- "\"$accepted\"" "$evidence/$name-search.log"
    "${offline[@]}" "$query" "$database" nearby "$longitude" "$latitude" 0.10 > "$evidence/$name-nearby.log"
    grep -F -- "$source_id" "$evidence/$name-nearby.log"
    "${offline[@]}" "$query" "$database" search "$excluded" > "$evidence/$name-excluded.log"
    test ! -s "$evidence/$name-excluded.log"
    sha256sum -- "$database" > "$evidence/$name-index.sha256"

    "${offline[@]}" timeout 90s "$plotter" "${chart_args[@]}" --prepare-cached --profile 2>&1 | \
        tee "$evidence/$name-warm.log"
    "${offline[@]}" timeout 90s "$plotter" "${chart_args[@]}" --area="$bounds" --view="$bounds" \
        --no-relief --rotation 19 --size 640x400 --frames 4 --snapshot "$evidence/$name.png" 2>&1 | \
        tee "$evidence/$name-vulkan.log"
    grep -Eq 'Ready with [1-9][0-9]* OpenSeaMap dataset\(s\)' "$evidence/$name-vulkan.log"
    test -s "$evidence/$name.png"
    sha256sum --check "$evidence/$name-index.sha256"
    "${offline[@]}" "$query" "$database" search "$accepted" > "$evidence/$name-offline-search.log"
    cmp -- "$evidence/$name-search.log" "$evidence/$name-offline-search.log"
    if grep -Eq 'Decoding OpenSeaMap|Preprocessing |Validation Error|VUID-[^ ]+|SYNC-HAZARD' \
        "$evidence/$name-warm.log" "$evidence/$name-vulkan.log"; then
        exit 1
    fi
done <<'CASES'
warnemuende|12.073,54.178,12.106,54.192|Alter Strom|Seestraße|12.0875412|54.1833371|openseamap:way:886430335
malchow|12.420,53.469,12.442,53.483|Drehbrücke Malchow|Lange Straße|12.4274754|53.4743147|openseamap:node:1731810778
CASES

"${offline[@]}" timeout 180s bash "$test_dir/openseamap_generations.sh" "$plotter" \
    "$work_dir/shared/portrayal" 2>&1 | tee "$evidence/generations.log"
