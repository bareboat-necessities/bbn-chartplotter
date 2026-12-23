#!/usr/bin/env bash
# Compare the pinned sources on every reader change. Full verification is
# opt-in because it downloads and decodes every regional pack.
set -euo pipefail
cmp tiles/OSEA-NOTICES.md docs/OSEA-NOTICES.md
for file in tiles/include/osea/{reader,identity,vocabulary,hydro}.hpp tiles/src/{public.hpp,frames.hpp,reader.cpp} tiles/LICENSE; do
    cmp "$file" "src/third_party/osea/${file##*/}"
done
root=$PWD
mode=$1
verify_depth_policy() {
    local market=$1 index=$2
    shift 2
    python3 "$root/tiles/tools/check-depth.py" "$market" "$index" "$@" ||
        python3 "$root/tiles-live/tools/check-depth.py" "$market" "$index" "$@"
}
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
check_grid() (
    # Use the pinned, independent geographic inventory. The live catalog
    # cannot establish completeness by reporting its own row count.
    cd tiles
    export OSEA_MARKET=${2:-europe}
    export OSEA_CONFIG=config
    if [[ $OSEA_MARKET != europe ]]; then OSEA_CONFIG=config/$OSEA_MARKET; fi
    source tools/release.sh
    frozen_coverage > "$work/frozen.json"
    check_bands "$work/frozen.json" "$1"
    public_inventory "$1"
    verify_depth_policy "$OSEA_MARKET" "$1"
    if [[ $OSEA_MARKET == europe ]]; then
        # The east Oslofjord b4 slice supplies both Approach and Harbor.
        jq -e 'any(.hydrography[]?; .kind == "modeled") and
               any(.tiles[]; .id == "b4_107500000_595000000.osea" and
                   (.features | length == 2 and all(.[]; type == "number" and . > 0)))' "$1" >/dev/null
    fi
    # Use the complete pack sizes even when a view needs only a slice.
    local limit=900000000
    if [[ $OSEA_MARKET == europe ]]; then limit=1000000000; fi
    jq -e --argjson catalog "$(stat -c %s "$1")" --argjson limit "$limit" '
        all(.assets[]; .bytes | type == "number" and . > 0 and . == floor) and
        ($catalog + ([.assets[].bytes] | add) +
         ([.tiles[].depth? | select(.)] | unique_by(.sha256) | map(.bytes) | add // 0) <= $limit)
    ' "$1" >/dev/null
    # A regional rebuild publishes usable snapshots before it finishes. The
    # checks above already require every frozen cell, so pull requests can
    # accept one. Full verification still needs the finished catalog.
    jq -e --arg mode "$mode" '.progress.complete == (.progress.pending == []) and
           (.progress.complete or $mode == "check-live") and
           (.bands|map(.band)) == [1,2,3,4,5] and
           all(.tiles[]|select(.id|startswith("b4_")); (.features | length) == 2)' "$1" >/dev/null
)
if [[ $1 == check-pin ]]; then
    (cd tiles && source tools/release.sh && frozen_coverage) |
        jq -e '.sourceCellCount == 13490 and (.sourceRegions | length) == .sourceCellCount' >/dev/null
    exit 0
fi
if [[ $1 == check-grid ]]; then check_grid "$(realpath "$2")"; exit 0; fi
[[ $1 == verify || $1 == check-live ]]
url=https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-europe-catalog-v6/catalog.json
grep -Fq "\"$url\"" src/downloader/osea_catalog.hpp
source tiles/tools/sources.sh
for country in europe australia japan; do
    url="https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-$country-catalog-v6/catalog.json"
    if [[ $country != europe ]]; then grep -Fq "\"$url\"" src/downloader/chart_provider.cpp; fi
    index=$work/$country.json
    fetch "$url" "$index" "" 33554432
    check_grid "$index" "$country"
    if [[ $country == europe ]]; then python3 tools/storage/pack.py --check-catalog "$index"; fi
    echo "Verified $country catalog $(hash_file "$index")"
    jq -r 'select(.progress.complete | not) |
        "::notice::Rebuild in progress, \(.progress.pending | length) of \(.progress.expected) regions pending"' "$index"
done
if [[ $1 == check-live ]]; then exit 0; fi
mkdir report
cmake -S tiles -B native -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DOSEA_GENERATOR=OFF
cmake --build native --parallel 4 --target osea-inspect
cmake -S . -B checker -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build checker --parallel 4 --target osea-product-check
for country in europe australia japan; do
    index=$work/$country.json
    mkdir "report/$country"
    native/osea-inspect "$index" --catalog-only
    # The reader has checked every pack name, URL, group and physical interval.
    jq -r '. as $m | (.assets | to_entries[] | [.value.url,.key,.value.sha256]),
        (.tiles[] | select(has("depth")) | (.depth.sha256+".depth.pack") as $key |
         [($m.assets[.pack].url | sub("[^/]+$";$key)),$key,.depth.sha256]) | @tsv' "$index" > "$work/packs"
    export -f fetch hash_file
    export work
    xargs -n3 -P4 bash -euc 'fetch "$1" "$work/$2" "$3" 134217728' _ < "$work/packs"
    verify_depth_policy "$country" "$index" --files
    jq -cS '[.bands,.sourceRegions,[.tiles[]|[.id,.display,.features]]]' "$index" | sha256sum > report/$country/coverage.sha256
    # Stream the complete geometry and attributes without storing a JSON dump.
    native/osea-inspect "$index" --verify --dump | sha256sum > report/$country/rows.sha256
    checker/osea-product-check "$index" > report/$country/models.tsv
    test "$(wc -l < report/$country/models.tsv)" -eq "$(jq '[.tiles[].features|length] | add' "$index")"
    {
        echo "$country catalog $(hash_file "$index") · $(stat -c %s "$index") bytes"
        jq -r '"Geography \([.assets[].bytes]|add) bytes · Depth \([.tiles[].depth? | select(.)] | unique_by(.sha256) | map(.bytes) | add // 0) bytes"' "$index"
        jq -r '.assets as $a | .tiles | group_by($a[.pack].band)[] |
            "Group \($a[.[0].pack].band) · \(length) physical slices · \(map(.features|length)|add) logical charts · \(map(.length)|add) bytes  "' "$index"
        sha256sum report/$country/models.tsv
    } | tee -a report/summary.md "$GITHUB_STEP_SUMMARY"
done
