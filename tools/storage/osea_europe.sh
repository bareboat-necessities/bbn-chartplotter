#!/usr/bin/env bash
# Compare the pinned sources on every reader change. Full verification is
# opt-in because it downloads and decodes every regional pack.
set -euo pipefail
cmp tiles/OSEA-NOTICES.md docs/OSEA-NOTICES.md
for file in tiles/include/osea/{reader,identity,vocabulary,hydro}.hpp \
            tiles/src/{columns,dictionary,frames,sha256}.hpp tiles/src/reader.cpp tiles/LICENSE; do
    cmp "$file" "src/third_party/osea/${file##*/}"
done
# Tests write their own slices with the generator's encoder.
cmp tiles/generator/frame.hpp tests/osea/frame.hpp
sed 's|"../src/columns.hpp"|<osea/columns.hpp>|' tiles/generator/frame.cpp | cmp - tests/osea/frame.cpp
root=$PWD
mode=$1
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
# A release has a build record and the smaller catalog that clients read.
check_grid() (
    local record=$1 client=$3
    # Use the pinned, independent geographic inventory. The live catalog
    # cannot establish completeness by reporting its own row count.
    cd tiles
    export OSEA_MARKET=$2
    export OSEA_CONFIG=config
    if [[ $OSEA_MARKET != europe ]]; then OSEA_CONFIG=config/$OSEA_MARKET; fi
    source tools/release.sh
    frozen_coverage > "$work/frozen.json"
    check_bands "$work/frozen.json" "$record"
    public_inventory "$record"
    python3 tools/check-depth.py "$OSEA_MARKET" "$record"
    if [[ $OSEA_MARKET == europe ]]; then
        # The east Oslofjord b4 slice supplies both Approach and Harbor.
        jq -e 'any(.hydrography[]?; .kind == "modeled") and
               any(.tiles[]; .id == "b4_107500000_595000000.osea" and
                   (.features | length == 2 and all(.[]; type == "number" and . > 0)))' "$record" >/dev/null
    fi
    # Both must describe the same charts, in files that the inventory names.
    inventory_of "$client" > "$work/inventory.json"
    zstd -dcq "$client" | jq -e --slurpfile record "$record" '
        def charts: [.tiles[] | [.id,.sha256,.length,.features,.depth.sha256]];
        .generation == $record[0].generation and charts == ($record[0] | charts)' >/dev/null
    # Use the complete pack sizes even when a view needs only a slice.
    local limit=900000000
    if [[ $OSEA_MARKET == europe ]]; then limit=1000000000; fi
    jq -e --argjson catalog "$(stat -c %s "$client")" --argjson limit "$limit" '
        [.releases[][].bytes] | all(.[]; type == "number" and . > 0 and . == floor) and
        $catalog + add <= $limit' "$work/inventory.json" >/dev/null
    # A regional rebuild publishes usable snapshots before it finishes. The
    # checks above already require every frozen cell, so pull requests can
    # accept one. Full verification still needs the finished catalog.
    jq -e --arg mode "$mode" '.progress.complete == (.progress.pending == []) and
           (.progress.complete or $mode == "check-live") and
           (.bands|map(.band)) == [1,2,3,4,5] and
           all(.tiles[]|select(.id|startswith("b4_")); (.features | length) == 2)' "$record" >/dev/null
)
if [[ $1 == check-pin ]]; then
    (cd tiles && source tools/release.sh && frozen_coverage) |
        jq -e '.sourceCellCount == 13490 and (.sourceRegions | length) == .sourceCellCount' >/dev/null
    exit 0
fi
if [[ $1 == check-grid ]]; then check_grid "$(realpath "$2")" europe "$(realpath "$3")"; exit 0; fi
[[ $1 == verify || $1 == check-live ]]
source tiles/tools/sources.sh
for country in europe australia japan; do
    url=https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-$country-catalog-v7
    source=src/downloader/chart_provider.cpp
    if [[ $country == europe ]]; then source=src/downloader/osea_catalog.hpp; fi
    grep -Fq "\"$url/charts.json.zst\"" "$source"
    index=$work/$country.json client=$work/$country/charts.json.zst
    mkdir "$work/$country"
    fetch "$url/catalog.json" "$index" "" 33554432
    fetch "$url/charts.json.zst" "$client" "" 33554432
    check_grid "$index" "$country" "$client"
    cp "$work/inventory.json" "$work/$country/inventory.json"
    if [[ $country == europe ]]; then python3 tools/storage/pack.py --check-catalog "$index"; fi
    echo "Verified $country catalog $(hash_file "$client")"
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
    index=$work/$country.json client=$work/$country/charts.json.zst inventory=$work/$country/inventory.json
    mkdir "report/$country"
    native/osea-inspect "$client" --catalog-only
    # The reader has checked every file name, address, group and interval.
    jq -r '.releases[] | to_entries[] | [.value.url,.key,.value.sha256] | @tsv' "$inventory" > "$work/packs"
    export -f fetch hash_file
    export folder=$work/$country
    xargs -n3 -P4 bash -euc 'fetch "$1" "$folder/$2" "$3" 134217728' _ < "$work/packs"
    jq -cS '[.bands,.sourceRegions,[.tiles[]|[.id,.display,.features]]]' "$index" | sha256sum > report/$country/coverage.sha256
    # Stream the complete geometry and attributes without storing a JSON dump.
    native/osea-inspect "$client" --verify --dump | sha256sum > report/$country/rows.sha256
    checker/osea-product-check "$client" > report/$country/models.tsv
    test "$(wc -l < report/$country/models.tsv)" -eq "$(jq '[.tiles[].features|length] | add' "$index")"
    {
        echo "$country catalog $(hash_file "$client") · $(stat -c %s "$client") bytes"
        jq -r '[.releases[] | to_entries[]] | group_by(.key | split(".")[1])[] |
            "\(length) \(.[0].key | split(".")[1]) files · \(map(.value.bytes) | add) bytes  "' "$inventory"
        jq -r '.assets as $a | .tiles | group_by($a[.pack].band)[] |
            "Group \($a[.[0].pack].band) · \(length) physical slices · \(map(.features|length)|add) logical charts · \(map(.length)|add) bytes  "' "$index"
        sha256sum report/$country/models.tsv
    } | tee -a report/summary.md "$GITHUB_STEP_SUMMARY"
done
