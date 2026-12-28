#!/usr/bin/env bash
set -euo pipefail

if (($# < 1 || $# > 2)); then
    printf 'Usage: %s CHARTPLOTTER [RAW_SEED_ROOT]\n' "$0" >&2
    exit 2
fi

plotter=$1
seed_root=${2:-}
if [[ -n "$seed_root" ]]; then
    for cell in US5BOSCD US5BOSCE; do
        if [[ ! -s "$seed_root/noaa-boston/noaa/$cell.zip" ]]; then
            printf 'Missing NOAA fixture %s/noaa-boston/noaa/%s.zip\n' "$seed_root" "$cell" >&2
            exit 2
        fi
    done
fi
if [[ -n "${CHART_API_LIVE_SANITIZER_OUTPUT:-}" ]]; then
    work_dir=$CHART_API_LIVE_SANITIZER_OUTPUT
    mkdir -- "$work_dir"
else
    work_dir=$(mktemp -d)
    trap 'rm -rf -- "$work_dir"' EXIT
fi

# A fixture root can supply per-case provider packages and portrayal assets.
# Without one, acquire the sources using the normal live provider path.
if [[ -z "$seed_root" ]]; then
    timeout 120s "$plotter" --prepare-catalogue --cache-dir "$work_dir/shared"
fi

# Fail offline runs that try to fetch an uncached resource even if the test
# environment has external network access.
offline=(env HTTP_PROXY=http://127.0.0.1:1 HTTPS_PROXY=http://127.0.0.1:1 ALL_PROXY=http://127.0.0.1:1
         http_proxy=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1
         NO_PROXY= no_proxy=)
render_view() {
    local name=$1 view=$2 rotation=$3
    shift 3
    "${offline[@]}" timeout 90s "$plotter" "${chart_args[@]}" --offline --size 640x400 --frames 4 \
        --view="$view" --rotation "$rotation" --snapshot "$case_dir/$name.png" "$@" 2>&1 | tee "$case_dir/$name.log"
    grep -Eq 'Ready with [1-9][0-9]* ENC cell\(s\)' "$case_dir/$name.log"
    test -s "$case_dir/$name.png"
}

verify_terrain_modes() {
    local view=$1
    render_view shaded "$view" 27 --relief-mode shaded </dev/null
    render_view nautical "$view" 27 --relief-mode 3d --tilt 65 </dev/null
    render_view exploration "$view" 27 --relief-mode exploration --relief-nautical off --tilt 65 </dev/null
    grep -Fq 'Relief draft first frame after' "$case_dir/exploration.log"
    if cmp -s "$case_dir/nautical.png" "$case_dir/exploration.png"; then
        printf 'Nautical and exploration terrain rendered identically for %s\n' "$name" >&2
        exit 1
    fi
}

check_diagnostics() {
    if grep -Eq 'Validation Error|VUID-[^ ]+|SYNC-HAZARD|ERROR: (AddressSanitizer|LeakSanitizer)|runtime error:' \
        "$case_dir"/*.log; then
        exit 1
    fi
}

while read -r name provider bounds detail; do
    printf '\nChecking %s (%s)\n' "$name" "$provider"
    case_dir="$work_dir/$name"
    cache="$case_dir/cache"
    mkdir -p "$cache/providers"
    chart_args=(--chart-provider "$provider" --area="$bounds" --prepare-jobs 1
                --cache-dir "$cache" --profile)
    prepare=(timeout 150s "$plotter" "${chart_args[@]}" --no-relief --prepare-only)
    if [[ -n "$seed_root" ]]; then
        cp -aL -- "$seed_root/$name/portrayal" "$cache/"
        cp -aL -- "$seed_root/$name/providers/$provider" "$cache/providers/"
        prepare=("${offline[@]}" "${prepare[@]}" --offline)
    else
        cp -a -- "$work_dir/shared/portrayal" "$cache/"
    fi
    "${prepare[@]}" </dev/null 2>&1 | tee "$case_dir/prepare.log"
    grep -Eq 'Ready with [1-9][0-9]* ENC cell\(s\), [1-9][0-9]* render batches and [1-9][0-9]* triangles' \
        "$case_dir/prepare.log"
    render_view overview "$bounds" 0 --no-relief </dev/null
    render_view detail "$detail" 27 --no-relief </dev/null
    if cmp -s "$case_dir/overview.png" "$case_dir/detail.png"; then
        printf 'The overview and rotated detail rendered identically for %s\n' "$name" >&2
        exit 1
    fi
    verify_terrain_modes "$detail"
    check_diagnostics
done <<'CASES'
elwis-koblenz elwis 7.60,50.30,7.67,50.33 7.622,50.310,7.646,50.321
elwis-mainz elwis 8.21,50.00,8.34,50.05 8.267,50.011,8.306,50.032
usace-pittsburgh usace -79.965,40.455,-79.928,40.483 -79.955,40.463,-79.938,40.478
usace-cincinnati usace -84.55,39.07,-84.47,39.12 -84.518,39.079,-84.493,39.099
CASES

printf '\nChecking NOAA Boston Harbor (noaa)\n'
case_dir="$work_dir/noaa-boston"
cache="$case_dir/cache"
mkdir -p "$cache"
chart_args=(--cell US5BOSCD --cell US5BOSCE --prepare-jobs 1
            --cache-dir "$cache" --profile)
prepare=(timeout 150s "$plotter" "${chart_args[@]}" --no-relief --prepare-only)
if [[ -n "$seed_root" ]]; then
    cp -aL -- "$seed_root/noaa-boston/portrayal" "$seed_root/noaa-boston/noaa" "$cache/"
    prepare=("${offline[@]}" "${prepare[@]}" --offline)
else
    cp -a -- "$work_dir/shared/portrayal" "$cache/"
fi
"${prepare[@]}" </dev/null 2>&1 | tee "$case_dir/prepare.log"
grep -Eq 'Ready with 2 ENC cell\(s\), [1-9][0-9]* render batches' "$case_dir/prepare.log"
name=noaa-boston
detail='-71.04,42.34,-70.99,42.37'
render_view overview '-89.7,30,-53.5,53' 0 --no-relief </dev/null
render_view detail "$detail" 27 --no-relief </dev/null
verify_terrain_modes "$detail"
check_diagnostics
