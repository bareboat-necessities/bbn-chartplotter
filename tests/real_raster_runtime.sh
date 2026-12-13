#!/usr/bin/env bash
set -euo pipefail

if (($# != 3)); then
    printf 'Usage: %s CHARTPLOTTER RASTER_FIXTURES OUTPUT_DIRECTORY\n' "$0" >&2
    printf 'RASTER_FIXTURES contains BSB_2235.rar and the unpacked brazil-1501 directory.\n' >&2
    exit 2
fi

chartplotter=$1
fixtures=$2
output=$3
mkdir -- "$output"

args=(--offline --size 640x400 --rotation 15 --prefetch-nm 0 --prepare-jobs 2 --profile)
export HTTP_PROXY=http://127.0.0.1:1 HTTPS_PROXY=http://127.0.0.1:1 ALL_PROXY=http://127.0.0.1:1
export http_proxy=$HTTP_PROXY https_proxy=$HTTPS_PROXY all_proxy=$ALL_PROXY NO_PROXY= no_proxy=
for provider in brasil peru; do
    result="$output/$provider"
    cache="$result/cache"
    mkdir -p "$cache"
    if [[ "$provider" == brasil ]]; then
        "$chartplotter" --offline --cache-dir "$cache" --import-brazil-raster "$fixtures/brazil-1501" \
            >"$result/import.log" 2>&1
        grep -Fq 'installed 1' "$result/import.log"
        cell=1501
        bounds='-43.194,-22.936,-43.124,-22.877'
    else
        mkdir -p "$cache/providers/peru/packages"
        cp "$fixtures/BSB_2235.rar" "$cache/providers/peru/packages/2235.rar"
        cell=2235
        bounds='-77.182,-12.074,-77.123,-12.026'
    fi
    for mode in standard shaded 3d exploration; do
        tilt=0
        if [[ "$mode" == 3d || "$mode" == exploration ]]; then
            tilt=65
        fi
        if [[ "$mode" == exploration ]]; then
            nautical=(--relief-nautical off)
        else
            nautical=()
        fi
        echo "Rendering $provider:$cell in $mode at ${tilt}°"
        timeout 90s "$chartplotter" "${args[@]}" --cache-dir "$cache" \
            --chart-provider "$provider" --chart-cell "$provider:$cell" \
            --area="$bounds" --view="$bounds" --relief-mode "$mode" --tilt "$tilt" \
            --frames 12 --snapshot "$result/$mode.png" "${nautical[@]}" >"$result/$mode.log" 2>&1
        grep -Eq 'Ready with [1-9][0-9]* raster chart\(s\)' "$result/$mode.log"
        grep -Fq 'Presented 12 frame(s)' "$result/$mode.log"
        if [[ "$mode" == standard || "$mode" == shaded ]]; then
            grep -Eq 'raster_uploads=[1-9][0-9]*' "$result/$mode.log"
        else
            grep -Fq 'Relief draft first frame after' "$result/$mode.log"
        fi
        if grep -Eq 'Validation Error|VUID-[^ ]+|SYNC-HAZARD|ERROR: (AddressSanitizer|LeakSanitizer)|runtime error:' \
            "$result/$mode.log"; then
            cat "$result/$mode.log" >&2
            exit 1
        fi
        test -s "$result/$mode.png"
    done
    sha256sum "$result"/*.png
done
