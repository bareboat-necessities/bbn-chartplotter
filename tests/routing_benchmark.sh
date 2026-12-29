#!/usr/bin/env bash
# Usage: bash tests/routing_benchmark.sh build new-output-directory
# Linux, GNU time. The reports include engine timing, graph sizes and evidence.
set -euo pipefail
build=${1:?supply a build directory}
output=${2:?supply a new output directory}
mkdir "$output"
timer=$(type -P time)
"$build/navigation-query-tests" --routing-fixture "$output/island" island
"$build/navigation-query-tests" --routing-fixture "$output/ocean" ocean
profile=(--vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 --minimum-ukc .5)
timed() {
    local name=$1
    shift
    "$timer" -a -o "$output/process.tsv" -f "$name %e %M" "$build/chartplotter" "$@" --offline
}
printf 'case elapsed_seconds peak_KiB\n' > "$output/process.tsv"
timed prep --prepare-routing -.01,-.01,.01,.01 --cache-dir "$output/island"
timed island --route-from -.01,0 --route-to .01,0 "${profile[@]}" --route-alternatives 2 \
    --cache-dir "$output/island" --route-report "$output/island.json" --route-export "$output/route.gpx"
timed revalidate --validate-route "$output/route.gpx" "${profile[@]}" --cache-dir "$output/island" \
    --route-report "$output/check.json"
# Equatorial WGS84 geodesics in a single depth area, no obstacles or graph search.
for pair in 5:0.041591999654 20:0.166367998616 100:0.83183999308 300:2.49551997924; do
    d=${pair%:*}
    x=${pair#*:}
    timed "$d" --route-from "-$x,0" --route-to "$x,0" "${profile[@]}" --cache-dir "$output/ocean" \
        --route-report "$output/$d.json"
done
# Four shards, each route obstructed at its midpoint.
for scenario in coastal north dateline; do
    "$build/navigation-query-tests" --routing-fixture "$output/$scenario" "$scenario"
done
for pair in 5:0.041591999654 20:0.166367998616 100:0.83183999308 300:2.49551997924 north:0.075 dateline:179.95; do
    d=${pair%:*}
    x=${pair#*:}
    scenario=coastal
    lat=0
    case $d in
        north) scenario=north; lat=80 ;;
        dateline) scenario=dateline ;;
    esac
    destination="$output/detour-$d"
    timed "detour-$d" --route-from "-$x,$lat" --route-to "$x,$lat" "${profile[@]}" --cache-dir "$output/$scenario" \
        --route-report "$destination.json" --route-export "$destination.gpx"
    timed "verify-$d" --validate-route "$destination.gpx" "${profile[@]}" --cache-dir "$output/$scenario" \
        --route-report "$destination-check.json"
done
# A downstream detour, with a bend beyond both endpoints.
"$build/navigation-query-tests" --routing-fixture "$output/hudson" hudson
for direction in outbound return; do
    start=-73.95,41.19
    end=-73.65,40.94
    if [[ $direction == return ]]; then start=-73.65,40.94; end=-73.95,41.19; fi
    destination="$output/hudson-$direction"
    timed "hudson-$direction" --route-from "$start" --route-to "$end" "${profile[@]}" --cache-dir "$output/hudson" \
        --route-report "$destination.json" --route-export "$destination.gpx"
    timed "verify-hudson-$direction" --validate-route "$destination.gpx" "${profile[@]}" --cache-dir "$output/hudson" \
        --route-report "$destination-check.json"
done
cat "$output/process.tsv"
wc -c "$output"/*/*.sqlite
