#!/bin/bash
# Compare an identical, immutable geographic snapshot in two separate caches.
set -euo pipefail
region=$1
cache_token=${NIED_CACHE_TOKEN:-}
unset NIED_CACHE_TOKEN
case "$region" in japan|australia|europe) ;; *) exit 2 ;; esac
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
export XDG_RUNTIME_DIR="$root/runtime" SDL_VIDEODRIVER=x11
mkdir -m 700 "$XDG_RUNTIME_DIR"
export VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)"
test -r "$VK_DRIVER_FILES"
dir=providers/openseamap
index=$dir/$region-catalog-v6-shared.json
mkdir -p evidence
chartplotter --cache-dir "$root/after" --prepare-catalogue
chartplotter --cache-dir "$root/after" "--download-osea-$region"
mkdir -p "$root/before/$dir"
cp -al "$root/after/$dir/packages" "$root/before/$dir/"
cp -a "$root/after/portrayal" "$root/before/"
jq -cS 'del(.generation,.hydrography,.tiles[].depth)' "$root/after/$index" > "$root/body"
jq -cS --arg sha "$(sha256sum "$root/body"|cut -d' ' -f1)" '.generation=$sha' "$root/body" > "$root/before/$index"
render() {
    xvfb-run -a -s '-screen 0 1440x960x24 -noreset' python3 tools/storage/osea_views.py "$region" "$1" "$root/$1" evidence
}
render before
# Preserve the existing HE622 survey cells, then process uncovered cells.
shopt -s nullglob
for file in "$root/after/$dir/packages/"*.depth.pack; do
    ln "$file" "$root/after/$dir/"
done
# A released model catalog is already populated. Reattaching would find
# no eligible owners and fail the generator's nonempty-output check.
if ! jq -e 'any(.hydrography[]?; .kind=="modeled")' "$root/after/$index" >/dev/null; then
    if [[ $region == japan && -n $cache_token ]]; then
        # Fetch only the shared, pinned helper when the reader checkout predates it.
        helper=tiles/tools/nied-cache.sh
        if [[ ! -f $helper ]]; then
            curl -fsSL --proto '=https' --max-time 30 \
                https://raw.githubusercontent.com/bareboat-necessities/osm-chart-tiles/fac2a2266cdb37cd4f3fdae15015f82b5a7232da/tools/nied-cache.sh \
                -o "$helper" || rm -f "$helper"
        fi
        if echo "153ea61e73ae3349f7e767eefb684b442f291e39ffa99e3482ef15db076df4d0  $helper" | sha256sum -c --status; then
            NIED_CACHE_TOKEN="$cache_token" bash "$helper" "$root/rasters" || echo 'Using upstream NIED sources'
        fi
    fi
    python3 tiles/tools/bathymetry.py "$region" "$root/after/$index" --exe tiles/build/generator/osea-bathymetry --cache "$root/rasters"
fi
python3 tiles/tools/check-depth.py "$region" "$root/after/$index" --files
for file in "$root/after/$dir/"*.depth.pack; do
    target="$root/after/$dir/packages/${file##*/}"
    if [[ ! $file -ef $target ]]; then mv "$file" "$target"; fi
done
chartplotter --cache-dir "$root/after" --offline "--download-osea-$region"
render after
if [[ $region == europe && ${OSEA_COMPARE_PREPARATION:-0} == 1 ]]; then
    for phase in before after; do
        bash tools/storage/regional-preparation.sh chartplotter osea-europe "" "$root/$phase"
    done
    cmp preparation-report/osea-europe-{before,after}/cold.cells
fi
