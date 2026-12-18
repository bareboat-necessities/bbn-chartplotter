#!/usr/bin/env bash
# Run from a directory with room for a complete collection and its prepared data.
set -euo pipefail
plotter=$1
region=$2
case "$region" in osea-europe|noaa-usa) ;; *) exit 2 ;; esac
cache=$(mktemp -d "$PWD/region.XXXXXXXX")
trap 'rm -rf -- "$cache"' EXIT
report=preparation-report/$region
mkdir -p "$report"
exec > >(tee "$report/summary.txt") 2>&1
echo "$region $(date -u) $(uname -m) $(nproc) CPUs"
df -h .
run() {
    local phase=$1 status=0
    shift
    local log="$report/$phase.log"
    echo "Starting $phase at $(date -u)"
    (while sleep 30; do tail -c 300 "$log" || true; df -h .; done) &
    local monitor=$!
    /usr/bin/time -f "$phase wall=%e user=%U system=%S peak_KiB=%M status=%x" -o "$report/$phase.time" \
        "$plotter" --cache-dir "$cache" "$@" >"$log" 2>&1 || status=$?
    kill "$monitor" 2>/dev/null || true
    cat "$report/$phase.time"
    tail -n 5 "$log"
    if (( status != 0 )); then
        grep -iE 'failed|error|missing|invalid' "$log" | tail -n 25 || true
        return 1
    fi
    du -sh "$cache"
}
run catalogue --prepare-catalogue
for attempt in 1 2 3; do
    if run "download-$attempt" "--download-$region"; then break; fi
    if (( attempt == 3 )); then exit 1; fi
    sleep 10
done
for phase in cold warm; do
    run "$phase" --offline --prepare-cached --prepare-jobs 4
    grep -E 'Cached ENC meshes ready: [1-9][0-9]*/' "$report/$phase.log"
done
