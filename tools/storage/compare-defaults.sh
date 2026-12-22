#!/usr/bin/env bash
# Compare the old and new layout on the same records, machine and executable.
set -euo pipefail
plotter=$1/chartplotter
bench=$1/feature-writers
out=$2
mkdir -p "$out"
work=$(mktemp -d "$PWD/shards.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
case $(uname -m) in
    x86_64) previous=8 ;;
    aarch64) previous=2 ;;
    *) exit 2 ;;
esac

# Do not include either network transfer or mesh preparation in index timings.
cache="$work/boston"
bash tests/download_radius.sh "$plotter" "$cache"
"$plotter" --prepare-catalogue --cache-dir "$cache"
"$plotter" --prepare-cached --offline --cache-dir "$cache"
for palette in day dusk night; do
    for shade in default 4 2; do
        extra=()
        if [[ $shade != default ]]; then extra=(--depth-shades "$shade"); fi
        prefix=$out/$palette-$shade
        "$plotter" --offline --cell US5BOSCD --cache-dir "$cache" --no-relief \
            --view=-71.06,42.34,-71.03,42.37 --size 960x640 --palette "$palette" \
            "${extra[@]}" --snapshot "$prefix.png" > "$prefix.log" 2>&1
        grep -Fq 'Ready with 1 ENC cell(s)' "$prefix.log"
        if [[ $shade != 2 ]] && grep -Eq 'Preprocessing |Preparing safety portrayal' "$prefix.log"; then
            echo "Unexpected rebuild for $prefix" >&2
            exit 1
        fi
    done
    cmp "$out/$palette-default.png" "$out/$palette-4.png"
done
if cmp -s "$out/day-default.png" "$out/day-2.png"; then
    echo 'Two shades did not change the Boston day view' >&2
    exit 1
fi

cache="$work/japan"
"$plotter" --prepare-catalogue --cache-dir "$cache"
"$plotter" --download-osea-japan --cache-dir "$cache"
"$plotter" --prepare-cached --offline --prepare-jobs 4 --cache-dir "$cache" > "$out/prepare.log" 2>&1
python3 tools/storage/feature_regions.py "$cache/providers/openseamap/japan-catalog-v6-shared.json" > "$work/japan.tsv"
python3 - "$cache" <<'PY'
from pathlib import Path
import sqlite3, sys
cache = Path(sys.argv[1])
with sqlite3.connect((cache / "features.sqlite").as_uri() + "?mode=ro", uri=True) as db:
    if db.execute("select count from feature_layout").fetchall() != [(4,)]:
        sys.exit("Expected four default feature shards")
if set(cache.glob("features.sqlite.part-*.sqlite")) != {cache / f"features.sqlite.part-{i}.sqlite" for i in range(4)}:
    sys.exit("Unexpected feature shard names")
PY
{
    uname -m
    "$bench" --query-japan "$cache/features.sqlite"
    for shards in "$previous" 4 4 "$previous"; do
        /usr/bin/time -f 'peak_KiB=%M fs_inputs=%I fs_outputs=%O' \
            "$bench" "$cache/features.sqlite" "$work/replay" "$shards" 4 parallel "$work/japan.tsv"
        du -sb "$work/replay"
        rm -rf -- "$work/replay"
    done
} 2>&1 | tee "$out/measurements.txt"
if [[ -n ${GITHUB_STEP_SUMMARY:-} ]]; then
    {
        echo '### Japan index replay on a hosted runner'
        echo '```'
        cat "$out/measurements.txt"
        echo '```'
    } >> "$GITHUB_STEP_SUMMARY"
fi
