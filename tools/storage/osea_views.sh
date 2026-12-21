#!/bin/bash
# Compare an identical, immutable geographic snapshot in two separate caches.
set -euo pipefail
region=$1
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
if [[ $region == europe ]]; then
    jq -cS 'del(.generation,.hydrography,.tiles[].depth)' "$root/after/$index" > "$root/body"
    jq -cS --arg sha "$(sha256sum "$root/body"|cut -d' ' -f1)" '.generation=$sha' "$root/body" > "$root/before/$index"
else
    cp "$root/after/$index" "$root/before/$index"
fi
render() {
    xvfb-run -a -s '-screen 0 1440x960x24 -noreset' python3 tools/storage/osea_views.py "$region" "$1" "$root/$1" evidence
}
render before
if [[ $region != europe ]]; then
    python3 tiles/tools/bathymetry.py "$region" "$root/after/$index" --exe tiles/build/generator/osea-bathymetry --cache "$root/rasters"
    python3 tiles/tools/check-depth.py "$region" "$root/after/$index" --files
    mv "$root/after/$dir/"*.depth.pack "$root/after/$dir/packages/"
fi
chartplotter --cache-dir "$root/after" --offline "--download-osea-$region"
render after
