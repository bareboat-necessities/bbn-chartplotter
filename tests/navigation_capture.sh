#!/bin/bash
set -eu
export XDG_RUNTIME_DIR=$(mktemp -d)
export VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)"
export SDL_VIDEODRIVER=x11
mkdir -p evidence
run_view() {
    local name=$1 size=$2 box=$3
    shift 3
    build/chartplotter --skip-setup --cache-dir cache --offline --size "$size" --view="$box" --no-relief "$@" >"evidence/$name.log" 2>&1 &
    local pid=$!
    sleep 8
    if kill -0 "$pid" 2>/dev/null; then
        local win
        win=$(xdotool search --onlyvisible --pid "$pid" | head -1)
        xdotool windowmove "$win" 0 0
        if [[ ${GITHUB_REF_NAME:-} == nav/readability || ${GITHUB_REF_NAME:-} == nav/imprint ]]; then
            sleep 2
            import -window root -crop "$size+0+0" "evidence/$name.png"
            if [ "$name" = extreme ]; then
                xdotool key ctrl+t
                sleep 2
                import -window root -crop "$size+0+0" evidence/notice.png
                xdotool key ctrl+g
                sleep 2
                import -window root -crop "$size+0+0" evidence/panel.png
            fi
            if [ "$name" = day ]; then
                xdotool key n space
                sleep 4
                import -window root evidence/course.png
                xdotool mousemove 1218 44 click 1
                sleep 4
                xdotool mousemove 1123 44 click 1
                sleep 2
                import -window root evidence/heading.png
                xdotool key ctrl+i ctrl+n ctrl+b ctrl+s
                sleep 2
                import -window root evidence/units.png
            fi
            kill "$pid" 2>/dev/null || true
            wait "$pid" || true
            return
        fi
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
if [[ ${GITHUB_REF_NAME:-} == nav/readability || ${GITHUB_REF_NAME:-} == nav/imprint ]]; then
    timeout 180 build/chartplotter --cache-dir cache --chart-provider noaa --area=-74.05,40.64,-73.96,40.76 --prepare-only --no-relief
    harbor=-74.04,40.66,-73.98,40.74
    run_view day 1280x800 "$harbor" --chart-provider noaa
    CHART_API_LOST=1 run_view lost 800x480 "$harbor" --chart-provider noaa --palette night
    CHART_API_STALE=1 run_view stale 1280x800 "$harbor" --chart-provider noaa --palette dusk
    CHART_API_ABSENT=1 run_view absent 1280x800 "$harbor" --chart-provider noaa --palette night
    CHART_API_ENHANCED=1 run_view zoom 800x480 -74.016,40.698,-74.012,40.702 --chart-provider noaa --rotation 30 --tilt 25
    CHART_API_WEAK=1 run_view warning 800x480 -74.015,40.699,-74.013,40.701 --chart-provider noaa
    run_view extreme 800x480 -74.0144,40.6996,-74.0136,40.7004 --chart-provider noaa
    for name in day lost stale absent zoom warning extreme course heading units notice panel; do test -s "evidence/$name.png"; done
    exit 0
fi
timeout 90 build/chartplotter --cache-dir cache --download-tides --download-currents --hydro-region=-74.04,40.66,-73.98,40.74 || true
timeout 150 build/chartplotter --cache-dir cache --chart-provider noaa --area=-74.05,40.64,-73.96,40.76 --prepare-only --no-relief || true
run_view harbor 1280x800 -74.04,40.66,-73.98,40.74 --chart-provider noaa
run_view zoom 800x480 -74.016,40.698,-74.012,40.702 --chart-provider noaa --rotation 30 --tilt 25
CHART_API_LOST=1 run_view night 800x480 -74.04,40.66,-73.98,40.74 --chart-provider noaa --palette night
run_view currents 1280x800 -74.08,40.59,-73.94,40.77 --chart-provider noaa
run_view overview 1280x800 -74.05,40.64,-73.96,40.76 --basemap-only --no-basemap
test -f evidence/overview.png
/usr/bin/time -v build/navigation-example cache/features.sqlite --benchmark 2>&1 | tee evidence/queries.log
run_view warning 800x480 -74.015,40.699,-74.013,40.701 --chart-provider noaa
run_view extreme 800x480 -74.0144,40.6996,-74.0136,40.7004 --chart-provider noaa
region() {
    local name=$1 provider=$2 box=$3
    shift 3
    timeout 70 build/chartplotter --cache-dir cache --prefetch-nm 0 --chart-provider "$provider" --area="$box" --prepare-only --no-relief "$@" >"evidence/$name-prepare.log" 2>&1 || tail -3 "evidence/$name-prepare.log"
    if [ "$provider" = noaa ]; then
        timeout 50 build/chartplotter --cache-dir cache --download-tides --download-currents --hydro-region="$box" || true
    fi
    run_view "$name" 1280x800 "$box" --chart-provider "$provider" "$@"
}
region hellgate noaa -73.944,40.770,-73.917,40.794
region bay noaa -122.49,37.79,-122.37,37.87
region chesapeake noaa -76.52,38.92,-76.39,39.00
region brasil brasil -46.36,-23.966,-46.27,-23.91 --chart-cell brasil:1712
region peru peru -77.175,-12.062,-77.137,-12.038 --chart-cell peru:2235
region rhine elwis 7.59805,50.29752,7.65195,50.32047
region amsterdam openseamap 4.893,52.374,4.920,52.385
region venice openseamap 12.328,45.421,12.356,45.434
region helsinki openseamap 24.935,60.134,24.995,60.154
region tokyo openseamap 139.74,35.57,139.85,35.65
region sydney openseamap 151.19,-33.87,151.26,-33.83
run_view fiji 800x480 179.8,-16.95,180,-16.65 --basemap-only --no-basemap
