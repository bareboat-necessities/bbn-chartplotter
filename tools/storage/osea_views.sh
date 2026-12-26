#!/bin/bash
# Compare an identical, immutable geographic snapshot in two separate caches.
set -euo pipefail
region=$1
mode=${2:---update-models}
case "$mode" in --published|--update-models) ;; *) exit 2 ;; esac
cache_token=${NIED_CACHE_TOKEN:-}
unset NIED_CACHE_TOKEN
case "$region" in japan|australia|europe) ;; *) exit 2 ;; esac
# The translator loads shared policy before dispatching client-catalog.
# The input catalog already selects the region. Its coverage directory
# (config/japan or config/australia) contains no translation policy.
policy_dir=$PWD/tiles/config
for policy in translation.json bindings.json; do
    if [[ ! -r $policy_dir/$policy ]]; then
        echo "Missing OSEA translator policy $policy_dir/$policy" >&2
        exit 1
    fi
done
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
export XDG_RUNTIME_DIR="$root/runtime" SDL_VIDEODRIVER=x11
mkdir -m 700 "$XDG_RUNTIME_DIR"
export VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)"
test -r "$VK_DRIVER_FILES"
dir=providers/openseamap
index=$dir/$region-catalog-v7.json.zst
store=$root/store
mkdir -p evidence
chartplotter --cache-dir "$root/after" --prepare-catalogue
chartplotter --cache-dir "$root/after" "--download-osea-$region"
mkdir -p "$root/before/$dir"
cp -al "$root/after/$dir/packages" "$root/before/$dir/"
cp -a "$root/after/portrayal" "$root/before/"
zstd -dcq "$root/after/$index" > "$root/client.json"
jq -cS 'del(.generation,.hydrography,.tiles[].depth) | .assets |= with_entries(select(.value.kind != "depth"))' \
    "$root/client.json" > "$root/body"
jq -cS --arg sha "$(sha256sum "$root/body"|cut -d' ' -f1)" '.generation=$sha' "$root/body" > "$root/before/$index"
render() {
    xvfb-run -a -s '-screen 0 1440x960x24 -noreset' python3 tools/storage/osea_views.py "$region" "$1" "$root/$1" evidence
}
render before
# Preserve the existing HE622 survey cells, then process uncovered cells.
# The published build record has the fields that clients do not need.
mkdir "$store"
curl -fLsS --proto '=https' --retry 3 --max-filesize 33554432 -o "$store/catalog.json" \
    "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-$region-catalog-v7/catalog.json"
test "$(jq -r .generation "$store/catalog.json")" = "$(jq -r .generation "$root/client.json")"
ln "$root/after/$dir/packages/"*.pack "$store/"
shopt -s nullglob
# A live catalog can have earlier models but lack a newly reviewed group.
# Keep its verified tiles and fetch only the missing source groups. A masked
# addition also rebuilds its overlapping co-owners. Never replace survey cells.
missing_models() {
    jq -ce --arg region "$region" --slurpfile live "$store/catalog.json" '
        ($live[0].hydrography // {}) as $used |
        [.[] | select(.region==$region and .redistribution=="approved" and
                      .navigationSuitable==false and (.localOnly|not))] |
        if length == 0 then error("No reviewed regional models") else
            group_by(.switch) | map({key:.[0].switch,
                value:map(. as $row | select($used[$row.dataset] == null or
                    ($used[$row.dataset] | del(.processingSha256)) != $row) | .dataset)}) | from_entries
        end' tiles/config/bathymetry.json
}
cp "$store/catalog.json" "$root/live.json"
if [[ $mode == --published ]]; then
    # Validate what an offline SDK user can install. Every chart and depth
    # slice must match its producer record, including tiles outside the views.
    jq -en --slurpfile build "$store/catalog.json" --slurpfile client "$root/client.json" '
        def inventory: [.tiles[] | [.id,.pack,.length,.sha256,.depth.sha256,.depth.bytes]] | sort;
        any($client[0].tiles[]; .depth != null) and
        (($build[0] | inventory) == ($client[0] | inventory))' >/dev/null
    echo "Testing the published $region chart and depth inventory"
else
    groups=$(missing_models)
    if jq -e 'any(.[]; length>0)' <<< "$groups" >/dev/null; then
        if [[ $region == japan && -n $cache_token ]]; then
            helper=tiles/tools/nied-cache.sh
            echo "153ea61e73ae3349f7e767eefb684b442f291e39ffa99e3482ef15db076df4d0  $helper" | sha256sum -c --status
            NIED_CACHE_TOKEN="$cache_token" bash "$helper" "$root/rasters" || echo 'Using upstream NIED sources'
        fi
        python3 tiles/tools/bathymetry.py "$region" --update-models "$store/catalog.json" --exe tiles/build/generator/osea-bathymetry --cache "$root/rasters"
    fi
    # Better grids can supersede a source completely. List it, and require every
    # cell with live depth to keep some.
    unattached=$(missing_models | jq -r '.[][]')
    if [[ -n $unattached ]]; then
        printf 'Reviewed %s models without a tile of their own:\n%s\n' "$region" "$unattached"
    fi
fi
python3 tiles/tools/check-depth.py "$region" "$store/catalog.json" --files --coverage-floor "$root/live.json"
if [[ $mode == --update-models ]]; then
    OSEA_CONFIG="$policy_dir" tiles/build/generator/osea-translate client-catalog "$store/catalog.json" "$store"
    cp "$store/charts.json.zst" "$root/after/$index"
    for file in "$store/"*.depth.pack; do
        target="$root/after/$dir/packages/${file##*/}"
        if [[ ! $file -ef $target ]]; then mv "$file" "$target"; fi
    done
fi
chartplotter --cache-dir "$root/after" --offline "--download-osea-$region"
render after
if [[ $region == europe && ${OSEA_COMPARE_PREPARATION:-0} == 1 ]]; then
    for phase in before after; do
        bash tools/storage/regional-preparation.sh chartplotter osea-europe "" "$root/$phase"
    done
    cmp preparation-report/osea-europe-{before,after}/cold.cells
fi
