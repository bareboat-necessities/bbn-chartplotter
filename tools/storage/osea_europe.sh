#!/usr/bin/env bash
# Read-only release rehearsal. The two products run on separate machines.
set -euo pipefail
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
mkdir "$work/input" report
base=https://github.com/bareboat-necessities/osm-chart-tiles/releases/download
working=a0bbe3ceb7ab3b411f519faaf50dfd0a646542b17cd6ad947f5bd5f18150c21f
published=cf18e8c154f84faee0e2d0a6d0ae95754a9cc278b54e0e8be23b0181549e323d
case "$1" in
    baseline)
        tag=tiles-europe-catalog-v2
        digest=$published
        src=comparison
        # Compile exactly the same report generator against the historical libraries.
        mkdir -p comparison/tools/storage
        cp tools/storage/osea_verify.cpp comparison/tools/storage/
        printf '\nadd_executable(osea-product-check EXCLUDE_FROM_ALL tools/storage/osea_verify.cpp)\ntarget_link_libraries(osea-product-check PRIVATE chart-data OpenSSL::Crypto)\n' >> comparison/CMakeLists.txt
        targets=(osea-inspect)
        generator=OFF ;;
    candidate)
        tag=tiles-europe-build-v2
        digest=$working
        src=.
        for file in tiles/include/osea/*.hpp tiles/src/{public.hpp,frames.hpp,reader.cpp} tiles/LICENSE; do
            cmp "$file" "src/third_party/osea/${file##*/}"
        done
        targets=(osea-inspect osea-translate)
        generator=ON ;;
    *) exit 2 ;;
esac
source tiles/tools/sources.sh
fetch "$base/$tag/$digest.catalog.json" "$work/input/catalog.json" "$digest" 33554432
jq -e '.progress.complete and (.progress.pending|length)==0' "$work/input/catalog.json" >/dev/null
cmake -S tiles -B native -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DOSEA_GENERATOR="$generator"
cmake --build native --parallel 4 --target "${targets[@]}"
cmake -S "$src" -B checker -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build checker --parallel 4 --target osea-product-check
start=$SECONDS
if [[ $1 == candidate ]]; then
    (cd tiles && ../native/generator/osea-translate validate "$work/input/catalog.json")
else
    native/osea-inspect "$work/input/catalog.json" --catalog-only
fi
# Both immutable manifests are pinned by SHA-256 before using any names or URLs.
jq -r '.assets|to_entries[]|select(.key|endswith(".pack"))|
       [.value.url,.key,.value.sha256]|@tsv' "$work/input/catalog.json" > "$work/packs"
export -f fetch hash_file
export work
xargs -n3 -P6 bash -euc 'fetch "$1" "$work/input/$2" "$3" 134217728' _ < "$work/packs"
dir=$work/input
if [[ $1 == candidate ]]; then
    dir=$work/charts
    (
        cd tiles
        config=config
        surface "$work/cache" broad
        geography "$work/cache"
        ../native/generator/osea-translate bands "$work/input" "$work/cache" "$dir"
    )
    echo "Acquisition, production and standalone pack validation took $((SECONDS-start)) seconds." >> report/summary.md
    rm -r "$work/input" "$work/cache"
fi
index=$dir/catalog.json
jq -e --arg hash "$working" '.sourceCatalogSHA256==$hash and
    ([.assets[].band]|unique)==[1,2,3,4,5,6] and (.tiles|length)==32887' "$index" >/dev/null
jq -cS '[.bands,.sourceRegions,[.tiles[]|[.id,.display,.features]]]' "$index" | sha256sum > report/coverage.sha256
echo "Catalog $(hash_file "$index")" >> report/summary.md
jq -r '.assets as $a | .tiles | group_by($a[.pack].band)[] |
       "Band \($a[.[0].pack].band) · \(length) charts · \(map(.length)|add) bytes  "' "$index" >> report/summary.md
cat report/summary.md
# Stream geometry and metadata. Never materialize a continent-sized JSON dump.
checker/osea-product-check "$index" > report/models.tsv &
model=$!
native/osea-inspect "$index" --verify --dump | sha256sum > report/rows.sha256
wait "$model"
test "$(wc -l < report/models.tsv)" -eq 32887
sha256sum report/models.tsv
