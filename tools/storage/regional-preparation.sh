#!/usr/bin/env bash
# Run from a directory with room for a complete collection and its prepared data.
set -euo pipefail
plotter=$1
region=$2
providers=()
radius=
prepare=()
case "$region" in
    noaa-liberty)
        providers=(--chart-provider noaa --no-relief)
        radius=-74.0445,40.6892,80
        ;;
    osea-japan)
        providers=(--chart-provider openseamap --no-relief)
        radius=139.8,35.5,80
        ;;
    osea-europe|noaa-usa) download=("--download-$region") ;;
    *) exit 2 ;;
esac
if [[ -n $radius ]]; then
    download=("--download-radius=$radius" "${providers[@]}")
    prepare=("--prepare-radius=$radius" "${providers[@]}")
fi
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
    if run "download-$attempt" "${download[@]}"; then break; fi
    if (( attempt == 3 )); then exit 1; fi
    sleep 10
done
if [[ -n $radius ]]; then
    # Confirm the selected coverage before starting either preparation timer.
    run coverage --offline "${download[@]}"
fi
for phase in cold warm; do
    run "$phase" --offline --prepare-cached --prepare-jobs 4 "${prepare[@]}"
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
python3 - "$cache" "$report" "$region" "$radius" <<'PYTHON'
import json
import math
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

def intersects(bounds):
    # Independent check against catalogue rectangles in Japan (no dateline crossing).
    lon, lat, nm = map(float, radius.split(","))
    west, south, east, north = bounds
    gap = math.radians(max(west - lon, lon - east, 0))
    phi = math.radians(lat)
    nearest = math.atan2(math.sin(phi), math.cos(phi) * math.cos(gap))
    theta = min(max(nearest, math.radians(south)), math.radians(north))
    return (math.sin(phi) * math.sin(theta) + math.cos(phi) * math.cos(theta) * math.cos(gap)
            >= math.cos(nm * 1852 / 6371008.8))


if region.startswith("osea-"):
    name = region.removeprefix("osea-")
    catalog = json.loads((cache / "providers/openseamap" / f"{name}-catalog-v5-shared.json").read_bytes())
    if not catalog.get("progress", {}).get("complete", True):
        sys.exit("Incomplete OSEA release")
    packs = {}
    for tile in catalog["tiles"]:
        if radius and not intersects(tile["bounds"]):
            continue
        cell = tile["id"].removesuffix(".osea")
        for offset in range(len(tile["features"])):
            identity = f"openseamap:b{int(cell[1]) + offset}{cell[2:]}"
            expected.add(identity)
            packs[identity] = tile["pack"]
    if radius:
        downloaded = {p.name for p in (cache / "providers/openseamap/packages").glob("*.pack")}
        if set(packs.values()) != downloaded or {packs.get(i) for i in selected} != downloaded:
            sys.exit("OSEA radius selection and downloaded packs differ")
else:
    expected = {p.stem for p in (cache / "noaa").glob("*.zip")}

if region == "noaa-liberty":
    if set(selected) != expected:
        sys.exit("NOAA radius selection and downloaded ZIPs differ")

limits = {
    "osea-japan": {"cold": 60, "warm": 1},
    "noaa-liberty": {"cold": 60, "warm": 1},
}.get(region, {})
summary = [f"### {region} · {len(expected)} cells", "", "| Pass | Wall seconds | Limit |", "|---|---:|---:|"]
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
    summary.append(f"| {phase} | {seconds:.2f} | {limits.get(phase, '—')} |")
    failed |= phase in limits and seconds > limits[phase]
print("\n".join(summary))
if "GITHUB_STEP_SUMMARY" in os.environ:
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as out:
        print("\n".join(summary), file=out)
if failed:
    sys.exit(f"{region} preparation exceeded its time budget")
PYTHON
