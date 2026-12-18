#!/bin/bash
set -eu
export XDG_RUNTIME_DIR=$(mktemp -d)
export VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)"
export SDL_VIDEODRIVER=x11
mkdir -p evidence
run_view() {
    local name=$1 size=$2 box=$3
    shift 3
    build/chartplotter --cache-dir cache --offline --size "$size" --view="$box" --no-relief "$@" >"evidence/$name.log" 2>&1 &
    local pid=$!
    sleep 8
    if kill -0 "$pid" 2>/dev/null; then
        local win
        win=$(xdotool search --onlyvisible --pid "$pid" | head -1)
        xdotool windowmove "$win" 0 0
        xdotool key ctrl+t ctrl+c
        sleep 4
        import -window root -crop "$size+0+0" "evidence/$name.png"
        if [ "$name" = harbor ]; then
            xdotool key ctrl+c
            sleep 1
            xdotool mousemove 608 395 click 1
            sleep 1
            import -window root "evidence/curve.png"
            xdotool mousemove 608 395 click 1
            xdotool key ctrl+t ctrl+c
        fi
        xdotool key ctrl+g ctrl+l ctrl+d
        sleep 2
        import -window root -crop "$size+0+0" "evidence/$name-panel.png"
        xdotool key Escape
        sleep 1
        kill "$pid" 2>/dev/null || true
    else
        cat "evidence/$name.log" | tail -25
    fi
    wait "$pid" || true
}
timeout 90 build/chartplotter --cache-dir cache --download-tides --download-currents --hydro-region=-74.04,40.66,-73.98,40.74 || true
timeout 150 build/chartplotter --cache-dir cache --chart-provider noaa --area=-74.05,40.64,-73.96,40.76 --prepare-only --no-relief || true
run_view harbor 1280x800 -74.04,40.66,-73.98,40.74 --chart-provider noaa
run_view zoom 800x480 -74.016,40.698,-74.012,40.702 --chart-provider noaa --rotation 30 --tilt 25
BBN_LOST=1 run_view night 800x480 -74.04,40.66,-73.98,40.74 --chart-provider noaa --palette night
run_view currents 1280x800 -74.08,40.59,-73.94,40.77 --chart-provider noaa
run_view overview 1280x800 -74.05,40.64,-73.96,40.76 --basemap-only --no-basemap
test -f evidence/overview.png
