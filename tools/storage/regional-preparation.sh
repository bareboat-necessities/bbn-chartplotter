#!/usr/bin/env bash
# Run from a directory with room for a complete collection and its prepared data.
set -euo pipefail
plotter=$1
region=$2
storage=${3:-}
if [[ -n $storage && ( $region != osea-europe || ( $storage != nvme && $storage != microsd ) ) ]]; then
    echo 'Optional storage target requires osea-europe and either nvme or microsd' >&2
    exit 2
fi
providers=()
radius=
case "$region" in
    noaa-liberty)
        providers=(--chart-provider noaa --no-relief)
        radius=-74.0445,40.6892,80
        ;;
    osea-japan)
        providers=(--chart-provider openseamap --no-relief)
        radius=139.8,35.5,80
        ;;
    osea-japan-full) download=(--download-osea-japan) ;;
    osea-europe|osea-australia|noaa-usa) download=("--download-$region") ;;
    *) exit 2 ;;
esac
if [[ -n $radius ]]; then
    download=("--download-radius=$radius" "${providers[@]}")
fi
cache=$(mktemp -d "$PWD/region.XXXXXXXX")
trap 'rm -rf -- "$cache"' EXIT
report=preparation-report/$region${storage:+-$storage}
snapshot=${4:-}
if [[ -n $snapshot ]]; then
    [[ $region == osea-europe && -z $storage && $snapshot =~ /(before|after)$ ]] || exit 2
    report+=-${snapshot##*/}
    # Copy inputs only. Viewer caches already contain prepared viewport cells.
    provider=providers/openseamap
    mkdir -p "$cache/$provider"
    cp -a "$snapshot/portrayal" "$cache/"
    cp "$snapshot/$provider/europe-catalog-v6-shared.json" "$cache/$provider/"
    # The snapshot can be on the container's temporary filesystem while
    # the benchmark cache lives on a separate workspace mount.
    packages="$snapshot/$provider/packages"
    if [[ $(stat -c %d "$packages") == $(stat -c %d "$cache/$provider") ]]; then
        cp -al "$packages" "$cache/$provider/"
    else
        cp -a "$packages" "$cache/$provider/"
    fi
    providers=(--chart-provider openseamap --no-relief)
fi
mkdir -p "$report"
exec > >(tee "$report/summary.txt") 2>&1
echo "$region $(date -u) $(uname -m) $(nproc) CPUs"
if [[ -n $storage ]]; then
    echo "Requested storage target: $storage"
    if [[ -r /proc/device-tree/model ]]; then tr -d '\0' </proc/device-tree/model; echo; fi
    if command -v findmnt >/dev/null; then findmnt -T "$cache" -o SOURCE,TARGET,FSTYPE; fi
fi
df -h .
run() {
    local phase=$1 status=0
    shift
    local log="$report/$phase.log"
    echo "Starting $phase at $(date -u)"
    (while sleep 30; do tail -c 300 "$log" || true; df -h .; done) &
    local monitor=$!
    /usr/bin/time -f "$phase wall=%e user=%U system=%S peak_KiB=%M fs_outputs=%O status=%x" -o "$report/$phase.time" \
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
if [[ -z $snapshot ]]; then
    run catalogue --prepare-catalogue
    for attempt in 1 2 3; do
        if run "download-$attempt" "${download[@]}"; then break; fi
        if (( attempt == 3 )); then exit 1; fi
        sleep 10
    done
else
    run coverage --offline "${download[@]}"
fi
if [[ -n $radius ]]; then
    # Confirm the selected coverage before starting either preparation timer.
    run coverage --offline "${download[@]}"
fi
writers=()
if [[ -n ${FEATURE_WRITERS:-} ]]; then
    writers=(--feature-writers "$FEATURE_WRITERS")
    echo "Feature writer limit $FEATURE_WRITERS"
fi
for phase in cold warm; do
    run "$phase" --offline --prepare-cached --profile "${writers[@]}" --prepare-jobs "${PREPARE_JOBS:-4}" "${providers[@]}"
    grep -E 'ENC stages|Cached ENC profile|Preparation utilization|Feature writer|Cached preparation budget|Resuming individual|Reservations .*pending' "$report/$phase.log" || true
    if [[ $phase == cold ]]; then
        echo "Source locks $(find "$cache" -type f -name '*.source.lock' | wc -l)"
        echo "Files $(find "$cache" -type f | wc -l)"
    fi
    # Worker diagnostics can share a line with a progress message. Use
    # the published inventory for identity checks after each timed run.
    python3 - "$cache" > "$report/$phase.cells" <<'PYTHON'
from pathlib import Path
import sqlite3
import sys

cache = Path(sys.argv[1])
with sqlite3.connect((cache / "chart-inventory.sqlite").as_uri() + "?mode=ro", uri=True) as db:
    for cell, manifest in db.execute("""
        SELECT h.identity, r.generation_manifest FROM head h JOIN revision r ON h.active=r.id
        WHERE h.collection='installed' ORDER BY h.identity
    """):
        if not manifest or not (cache / manifest).is_file():
            sys.exit(f"{cell} missing its publication manifest")
        print(cell)
PYTHON
done
python3 - "$cache" "$report" "$region" "$radius" "$storage" <<'PYTHON'
import json
import os
from pathlib import Path
import re
import sys

cache, report = map(Path, sys.argv[1:3])
region = sys.argv[3]
expected = set()
radius = sys.argv[4]
if radius:
    coverage = (report / "coverage.log").read_text()
    selected = re.findall(r"^Charts \[\d+/\d+\] (\S+): cached$", coverage, re.M)
    if not selected or len(selected) != len(set(selected)):
        sys.exit("Missing or duplicate radius coverage")

if region.startswith("osea-"):
    name = region.removeprefix("osea-").removesuffix("-full")
    catalog = json.loads((cache / "providers/openseamap" / f"{name}-catalog-v6-shared.json").read_bytes())
    if not catalog.get("progress", {}).get("complete", True):
        sys.exit("Incomplete OSEA release")
    # A radius selects entire packs. Normal --prepare-cached imports every
    # active band in each downloaded pack, including neighbouring slices.
    downloaded = {p.name for p in (cache / "providers/openseamap/packages").glob("*.pack")}
    packs = {}
    for tile in catalog["tiles"]:
        if radius and tile["pack"] not in downloaded:
            continue
        cell = tile["id"].removesuffix(".osea")
        for offset in range(len(tile["features"])):
            identity = f"openseamap:b{int(cell[1]) + offset}{cell[2:]}"
            expected.add(identity)
            packs[identity] = tile["pack"]
    if radius and (len(selected) != len(downloaded) or {packs.get(i) for i in selected} != downloaded):
        sys.exit("OSEA radius selection and downloaded packs differ")
else:
    expected = {p.stem for p in (cache / "noaa").glob("*.zip")}
    if radius and set(selected) != expected:
        sys.exit("NOAA radius selection and downloaded ZIPs differ")

print("Worker count", os.getenv("PREPARE_JOBS") or "4")
limits = {
    "osea-japan": {"cold": 24, "warm": 0.5},
    "noaa-liberty": {"cold": 40, "warm": 0.5},
}.get(region, {})
storage = sys.argv[5]
if storage:
    limits = {"cold": {"nvme": 600, "microsd": 1500}[storage]}
title = report.name
summary = [f"### {title} · {len(expected)} cells", "", "| Pass | Wall seconds | Limit |", "|---|---:|---:|"]
failed = False
for phase in ("cold", "warm"):
    log = (report / f"{phase}.log").read_text(errors="replace")
    ready = (report / f"{phase}.cells").read_text().splitlines()
    if f"Cached ENC meshes ready: {len(expected)}/{len(expected)} " not in log:
        sys.exit(f"{phase} missing complete CLI summary")
    if not expected or set(ready) != expected or len(ready) != len(expected):
        sys.exit(f"{phase} coverage mismatch, expected {len(expected)}, prepared {len(ready)}, missing {sorted(expected-set(ready))[:5]}")
    if phase == "warm" and re.search(r"Preprocessing |Preparing safety portrayal ", log):
        sys.exit("Warm preparation unexpectedly rebuilt meshes")
    seconds = float(re.search(r"wall=([0-9.]+)", (report / f"{phase}.time").read_text())[1])
    if seconds:
        print(phase, "charts/s", round(len(expected) / seconds, 2))
    summary.append(f"| {phase} | {seconds:.2f} | {limits.get(phase, '—')} |")
    if phase in limits:
        failed |= seconds >= limits[phase] if storage else seconds > limits[phase]
if region == "osea-europe":
    for pattern in ("features*.sqlite", "*.mesh"):
        print(pattern, "bytes after warm pass", sum(p.stat().st_size for p in cache.rglob(pattern)))
print("\n".join(summary))
if "GITHUB_STEP_SUMMARY" in os.environ:
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as out:
        print("\n".join(summary), file=out)
if failed:
    sys.exit(f"{region} preparation exceeded its time budget")
PYTHON
