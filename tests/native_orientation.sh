#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?usage: native_orientation.sh PLOTTER SEED_CACHE}")
seed=$(realpath "${2:?pass a cache with US5BOSCD.zip and the IHO catalogue}")
# Status assertions below match English viewer labels.
export LC_ALL=C.UTF-8 CHART_API_STATUS_TRACE=1
work=$(mktemp -d)
cache="$work/cache"
plotter_pid=
cleanup() {
    local status=$?
    if [[ -n "$plotter_pid" ]]; then
        kill "$plotter_pid" 2>/dev/null || true
        wait "$plotter_pid" 2>/dev/null || true
    fi
    if (( status != 0 )); then
        for log in "$work/"*.log; do
            [[ ! -f "$log" ]] || cat "$log" >&2
        done
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT

mkdir -p "$cache/noaa"
cp "$seed/noaa/US5BOSCD.zip" "$cache/noaa/"
cp -a "$seed/portrayal" "$cache/"
cat > "$cache/noaa/catalog-v1.txt" <<'EOF'
NOAA-ENC-COVERAGE-1 1
US5BOSCD -71.025 42.300 -70.950 42.375
EOF

snapshot() {
    local name=$1
    shift
    "$plotter" --offline --portrayal native --cell US5BOSCD --cache-dir "$cache" --size 640x400 --frames 2 --profile \
        --view=-71.016,42.326,-70.973,42.350 --snapshot "$work/$name.png" "$@" \
        > "$work/$name.log" 2>&1
    grep -Fq 'Ready with 1 ENC cell(s)' "$work/$name.log"
    test "$(od -An -N8 -tx1 "$work/$name.png" | tr -d '[:space:]')" = 89504e470d0a1a0a
}

snapshot default
snapshot level --rotation 0 --tilt 0
snapshot rotated --rotation 40
snapshot tilted --tilt 45
cmp "$work/default.png" "$work/level.png"
if cmp -s "$work/default.png" "$work/rotated.png" || cmp -s "$work/default.png" "$work/tilted.png"; then
    printf '%s\n' 'Vulkan rendered the same image after rotation or tilt.' >&2
    exit 1
fi

# Raising the transition threshold keeps the same tilted camera in chart mode.
snapshot at_default_threshold --tilt 60
snapshot at_raised_threshold --tilt 65 --relief-tilt-threshold 65
snapshot above_default_threshold --tilt 65
if grep -Fq 'Relief draft first frame after' "$work/at_default_threshold.log" "$work/at_raised_threshold.log"; then
    printf '%s\n' 'Terrain appeared at the configured tilt threshold.' >&2
    exit 1
fi
grep -Fq 'Relief draft first frame after' "$work/above_default_threshold.log"
if cmp -s "$work/at_raised_threshold.png" "$work/above_default_threshold.png"; then
    printf '%s\n' 'Crossing the terrain tilt threshold did not change the rendered Boston view.' >&2
    exit 1
fi

snapshot northwest --tilt 65 --relief-light-azimuth 315 --relief-light-elevation 20
cmp "$work/above_default_threshold.png" "$work/northwest.png"
snapshot west_southwest --tilt 65 --relief-light-azimuth 246
if cmp -s "$work/northwest.png" "$work/west_southwest.png"; then
    printf '%s\n' 'Changing the relief light bearing did not change the rendered Boston view.' >&2
    exit 1
fi

if "$plotter" --tilt 80.01 > "$work/out-of-range.log" 2>&1 ||
   ! grep -Fq -- '--tilt requires an angle from 0 to 80 degrees' "$work/out-of-range.log"; then
    printf '%s\n' 'An angle above 80 degrees was accepted.' >&2
    exit 1
fi

wait_for() {
    local description=$1 deadline=$((SECONDS + 20))
    shift
    until "$@"; do
        if (( SECONDS >= deadline )) || ! kill -0 "$plotter_pid" 2>/dev/null; then
            printf 'Chartplotter did not report %s.\n' "$description" >&2
            if [[ -n ${window:-} ]]; then
                xdotool getwindowname "$window" >&2 || true
            fi
            if [[ -f "$cache/last-noaa-view" ]]; then
                cat "$cache/last-noaa-view" >&2
            fi
            return 1
        fi
        sleep 0.1
    done
}

open_plotter() {
    local name=$1
    log="$work/$name.log"
    shift
    "$plotter" --skip-setup --offline --size 640x400 --cache-dir "$cache" "$@" > "$work/$name.log" 2>&1 &
    plotter_pid=$!
    wait_for 'the prepared chart' grep -Fq 'Ready with 1 ENC cell(s)' "$work/$name.log"
    window=$(timeout 10s xdotool search --sync --limit 1 --onlyvisible --name '^BBN Chartplotter')
    xdotool windowfocus --sync "$window"
}

status_matches() {
    local status
    status=$(grep '^Viewer status | ' "$log" | tail -1) && [[ $status =~ $1 ]]
}

close_plotter() {
    xdotool key Escape
    local deadline=$((SECONDS + 10))
    while kill -0 "$plotter_pid" 2>/dev/null; do
        if (( SECONDS >= deadline )); then
            printf '%s\n' 'Chartplotter did not close after Escape.' >&2
            return 1
        fi
        sleep 0.1
    done
    wait "$plotter_pid"
    plotter_pid=
}

open_plotter interactive --area=-71.013,42.329,-70.989,42.343
wait_for 'a level starting view' status_matches ' m/px$'
xdotool key e w
wait_for 'clockwise rotation and upward tilt' status_matches ' \| Rotation 15° \| Tilt 5°$'
xdotool key q s
wait_for 'the reversed keyboard changes' status_matches ' m/px$'
xdotool key q w
wait_for 'counterclockwise rotation' status_matches ' \| Rotation -15° \| Tilt 5°$'
xdotool key r
wait_for 'the level view after reset' status_matches ' m/px$'
xdotool mousemove --sync --window "$window" 280 240 mousedown 3
xdotool mousemove --sync --window "$window" 364 160 mouseup 3
wait_for 'the rotated and tilted mouse view' status_matches ' \| Rotation 24° \| Tilt 18°$'
xdotool key --repeat 20 w
wait_for 'keyboard tilt clamped at 80 degrees' status_matches ' \| Rotation 24° \| Tilt 80°'
wait_for 'available worldwide terrain' status_matches ' \| Worldwide draft relief'
close_plotter
if ! awk 'NR == 2 { saved = ($4 >= 23.5 && $4 < 24.5 && $5 == 80) } END { exit !saved }' "$cache/last-noaa-view"; then
    printf '%s\n' 'Chartplotter did not persist the rotated 80-degree view when closing.' >&2
    cat "$cache/last-noaa-view" >&2 || true
    exit 1
fi

open_plotter restart
wait_for 'the saved 80-degree tilt after restart' status_matches ' \| Rotation 24° \| Tilt 80°'
xdotool key r
wait_for 'the level view after resetting 80-degree tilt' status_matches ' m/px$'
close_plotter

if grep -Eq 'Validation Error|VUID-[^ ]+|SYNC-HAZARD' "$work/"*.log; then
    exit 1
fi
