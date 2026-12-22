#!/usr/bin/env bash
# Live public-product smoke test: no manual depth download or raw source input.
set -euo pipefail
root=$(mktemp -d)
trap 'rm -rf -- "$root"' EXIT
export VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)"
test -r "$VK_DRIVER_FILES"
export SDL_VIDEODRIVER=x11
export XDG_RUNTIME_DIR="$root/runtime"
mkdir -m 700 "$XDG_RUNTIME_DIR"
cell=openseamap:b4_1155000000_-320000000
view=(--chart-provider openseamap --no-relief --no-basemap-auto-download
      --view=115.45,-32.08,115.66,-31.96 --size 980x636 --prepare-jobs 2)

render() {
    local cache=$1 name=$2
    shift 2
    timeout 150s xvfb-run -a -s '-screen 0 1280x800x24 -noreset' \
        chartplotter --cache-dir "$cache" "${view[@]}" "$@" --snapshot "$root/$name.png" \
        2>&1 | tee "$root/$name.log"
    grep -Fq 'Ready with ' "$root/$name.log"
}

check_depth() {
    local cache=$1
    local packs=("$cache"/providers/openseamap/packages/*.depth.pack)
    test -f "${packs[0]}"
    for pack in "${packs[@]}"; do
        # Enrichment must come from the public immutable pack.
        local name=${pack##*/}
        printf '%s  %s\n' "${name%.depth.pack}" "$pack" | sha256sum -c -
    done
    chart-query "$cache/chart-inventory.sqlite" inventory installed "$cell" > "$root/depth.jsonl"
    grep -Eq '"providerFingerprint":"hydro6-[a-f0-9]{64}'"${2:-}"'"' "$root/depth.jsonl"
}

# A cold viewport must acquire the supplements automatically.
chartplotter --prepare-catalogue --cache-dir "$root/cold"
render "$root/cold" cold
check_depth "$root/cold"

# Simulate an existing geography-only cache, with verified geography and
# its current catalog. Prepare the base while offline, then go online.
provider=providers/openseamap
mkdir -p "$root/upgrade/$provider/packages"
cp -a "$root/cold/portrayal" "$root/upgrade/"
cp -a "$root/cold/$provider/"*-catalog-v6-shared.json* "$root/upgrade/$provider/"
for pack in "$root/cold/$provider/packages/"*.pack; do
    if [[ $pack != *.depth.pack ]]; then ln "$pack" "$root/upgrade/$provider/packages/"; fi
done
render "$root/upgrade" plain --offline
chart-query "$root/upgrade/chart-inventory.sqlite" inventory installed "$cell" > "$root/plain.jsonl"
grep -Fq '"providerFingerprint":"' "$root/plain.jsonl"
if grep -Fq '"providerFingerprint":"hydro6-' "$root/plain.jsonl"; then
    echo 'Unexpected modeled depth before going online' >&2
    exit 1
fi
# Unlike --snapshot this follows the interactive viewport and exercises
# both the preview and refinement scheduler.
timeout 150s xvfb-run -a -s '-screen 0 1280x800x24 -noreset' \
    bash -eu -s -- "$root/upgrade" "$cell" "$root/interactive.log" "${view[@]}" <<'RUN'
cache=$1 cell=$2 log=$3
shift 3
chartplotter --cache-dir "$cache" "$@" > "$log" 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || :; wait "$pid" 2>/dev/null || :' EXIT
for ((i=0; i<120; ++i)); do
    kill -0 "$pid"
    if chart-query "$cache/chart-inventory.sqlite" inventory installed "$cell" 2>/dev/null |
        grep -E '"providerFingerprint":"hydro6-[a-f0-9]{64}"' >/dev/null; then
        exit 0
    fi
    sleep 1
done
cat "$log" >&2
exit 1
RUN
check_depth "$root/upgrade"
render "$root/upgrade" upgraded --offline
! cmp -s "$root/plain.png" "$root/upgraded.png"

# The Tokyo Bay entrance has native Coastal models but no detailed companion.
cell=openseamap:b5_1397500000_350000000
view=(--chart-provider openseamap --no-relief --no-basemap-auto-download
      --view=139.69,35.16,139.84,35.23 --size 1280x800 --prepare-jobs 2)
mkdir "$root/japan"
cp -a "$root/cold/portrayal" "$root/japan/"
render "$root/japan" context
check_depth "$root/japan" '@b3_1387500000_350000000[.]osea'
render "$root/japan" reopened --offline
cmp "$root/context.png" "$root/reopened.png"
