#!/bin/bash
# Run after paired.py. Use a new results directory and fresh terrain workspace.
set -euo pipefail
BASE=$(realpath "${1:?baseline build}")
BUILD=$(realpath "${2:?candidate build}")
INPUTS=$(realpath "${3:?input directory}")
PAIRED=$(realpath "${4:?paired.py output}")
mkdir "${5:?new results directory}"
OUT=$(realpath "$5")
cd "$(dirname "$0")"
export PYTHONDONTWRITEBYTECODE=1
python3 summary.py "$PAIRED" "$BUILD/storage-audit" > "$OUT/report.json"
python3 retire.py "$BASE" "$BUILD" "$PAIRED" > "$OUT/removal.json"
"$BUILD/storage-compression" "$PAIRED"/after-3/{noaa,inland,osea}/features.sqlite > "$OUT/compression.jsonl"
python3 layout.py "$PAIRED/after-3/osea/features.sqlite" > "$OUT/layout.jsonl"
python3 warm.py "$BASE" "$BUILD" "$INPUTS" "$PAIRED" > "$OUT/warm.json"
python3 pages.py "$BUILD" "$PAIRED/after-3/osea/features.sqlite" > "$OUT/pages.json"
python3 statements.py "$BUILD" "$PAIRED/after-3/osea/features.sqlite" > "$OUT/statements.json"
terrain=$(mktemp -d)
trap 'rm -rf -- "$terrain"' EXIT
"$BUILD/relief-tests" --write-cached-relief "$terrain"
"$BUILD/chartplotter" --prepare-cached-relief --offline --prepare-jobs 2 --relief-providers etopo --cache-dir "$terrain"
"$BUILD/chartplotter" --prepare-relief --offline --size 640x400 --view=-71.41,42.31,-70.95,42.53 \
    --prepare-jobs 2 --cache-dir "$terrain"
"$BUILD/storage-certificates" "$terrain/certificates.sqlite3"
python3 other.py "$PAIRED" "$terrain" > "$OUT/other.json"
