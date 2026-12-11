#!/usr/bin/env bash
set -euo pipefail

if (($# < 1 || $# > 2)); then
    printf 'Usage: %s CHARTPLOTTER [RAW_SEED_ROOT]\n' "$0" >&2
    exit 2
fi

plotter=$1
query=$(dirname -- "$plotter")/chart-query
index_check=$(dirname -- "${BASH_SOURCE[0]}")/check_live_inland_index.py
seed_root=${2:-}
work_dir=$(mktemp -d)
trap 'rm -rf -- "$work_dir"' EXIT
evidence=${BBN_INLAND_EVIDENCE_DIR:-$work_dir/evidence}
mkdir -p -- "$evidence"
test -x "$query"
sha256sum -- "$plotter" "$query" > "$evidence/binaries.sha256"

# A fixture root can supply per-case provider packages and portrayal assets.
# Without one, acquire the sources using the normal live provider path.
if [[ -z "$seed_root" ]]; then
    timeout 120s "$plotter" --prepare-catalogue --cache-dir "$work_dir/shared" 2>&1 | tee "$evidence/catalogue.log"
fi

# Fail offline runs that try to fetch an uncached resource even if the test
# environment has external network access.
offline=(env HTTP_PROXY=http://127.0.0.1:1 HTTPS_PROXY=http://127.0.0.1:1 ALL_PROXY=http://127.0.0.1:1
         http_proxy=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 all_proxy=http://127.0.0.1:1
         NO_PROXY= no_proxy=)
render_view() {
    local name=$1 view=$2 rotation=$3
    "${offline[@]}" timeout 90s "$plotter" "${chart_args[@]}" --offline --size 640x400 --frames 4 \
        --view="$view" --rotation "$rotation" --snapshot "$case_evidence/$name.png" 2>&1 | \
        tee "$case_evidence/$name.log"
    grep -Eq 'Ready with [1-9][0-9]* ENC cell\(s\)' "$case_evidence/$name.log"
    test -s "$case_evidence/$name.png"
}

check_index() {
    "${offline[@]}" python3 "$index_check" -- "$query" "$feature_db" "$cache/chart-inventory.sqlite" \
        "$case_evidence/$1" "$provider" "$search" "$object_type" "$inspection_point" "$source_attribute"
}

while IFS='|' read -r name provider bounds detail search object_type inspection_point source_attribute; do
    printf '\nChecking %s (%s)\n' "$name" "$provider"
    case_dir="$work_dir/$name"
    case_evidence="$evidence/$name"
    cache="$case_dir/cache"
    feature_db="$case_dir/selected-features.sqlite"
    mkdir -p -- "$cache/providers" "$case_evidence"
    chart_args=(--chart-provider "$provider" --area="$bounds" --no-relief --prepare-jobs 1
                --cache-dir "$cache" --feature-db "$feature_db" --profile)
    prepare=(timeout 150s "$plotter" "${chart_args[@]}" --prepare-only)
    if [[ -n "$seed_root" ]]; then
        cp -aL -- "$seed_root/$name/portrayal" "$cache/"
        cp -aL -- "$seed_root/$name/providers/$provider" "$cache/providers/"
        prepare=("${offline[@]}" "${prepare[@]}" --offline)
    else
        cp -a -- "$work_dir/shared/portrayal" "$cache/"
    fi
    { time "${prepare[@]}" </dev/null; } 2>&1 | tee "$case_evidence/prepare.log"
    grep -Eq 'Ready with [1-9][0-9]* ENC cell\(s\), [1-9][0-9]* render batches and [1-9][0-9]* triangles' \
        "$case_evidence/prepare.log"
    check_index cold
    { time "${offline[@]}" timeout 150s "$plotter" "${chart_args[@]}" --offline --prepare-only </dev/null; } 2>&1 | \
        tee "$case_evidence/warm-prepare.log"
    grep -Eq 'Ready with [1-9][0-9]* ENC cell\(s\), [1-9][0-9]* render batches and [1-9][0-9]* triangles' \
        "$case_evidence/warm-prepare.log"
    render_view overview "$bounds" 0 </dev/null
    render_view detail "$detail" 27 </dev/null
    check_index offline
    diff -ru "$case_evidence/cold" "$case_evidence/offline"
    if grep -Eq 'Preprocessing |GDAL dictionaries omitted|S-101 geometry portrayal used' \
        "$case_evidence/warm-prepare.log" "$case_evidence/overview.log" "$case_evidence/detail.log"; then
        printf 'An offline restart decoded or preprocessed cached charts for %s\n' "$name" >&2
        exit 1
    fi
    if cmp -s "$case_evidence/overview.png" "$case_evidence/detail.png"; then
        printf 'The overview and rotated detail rendered identically for %s\n' "$name" >&2
        exit 1
    fi
    if grep -Eq 'Validation Error|VUID-[^ ]+|SYNC-HAZARD' "$case_evidence"/*.log; then
        exit 1
    fi
done <<'CASES'
elwis-koblenz|elwis|7.60,50.30,7.67,50.33|7.622,50.310,7.646,50.321|Schleuse Lahnstein|LockBasin|7.61334,50.30795|OBJNAM
elwis-mainz|elwis|8.21,50.00,8.34,50.05|8.267,50.011,8.306,50.032|Theodor Heuss|Bridge|8.27666,50.00660|VERCLR
usace-pittsburgh|usace|-79.965,40.455,-79.928,40.483|-79.955,40.463,-79.938,40.478|30th St Bridge Back Channel|Bridge|-79.979101,40.463983|VERCLR
usace-cincinnati|usace|-84.55,39.07,-84.47,39.12|-84.518,39.079,-84.493,39.099|Purple People Bridge|Bridge|-84.49908,39.09946|OBJNAM
CASES
