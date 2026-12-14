#!/usr/bin/env bash
set -euo pipefail

build=${1:-build}
logs="$build/memcheck"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$logs"
export XDG_RUNTIME_DIR="$work/runtime"
mkdir -m 700 "$XDG_RUNTIME_DIR"
export SDL_VIDEODRIVER=x11 DBUS_SESSION_BUS_ADDRESS=disabled: DBUS_SYSTEM_BUS_ADDRESS=disabled:
export LP_NUM_THREADS=2
export VK_DRIVER_FILES="${VK_DRIVER_FILES:-$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)}"
test -r "$VK_DRIVER_FILES"

memcheck=(valgrind --tool=memcheck --leak-check=full --num-callers=24 --keep-debuginfo=yes
          "--show-leak-kinds=definite,indirect,possible" "--errors-for-leak-kinds=definite,indirect" --error-exitcode=99)
failed=0
check() {
    local name=$1
    shift
    echo "Checking $name"
    if ! timeout --kill-after=15s 240s "$@" 2>&1 | tee "$logs/$name.log"; then
        echo "Memcheck or fixture failed for $name" >&2
        failed=1
    fi
}

for fixture in cache loader-selection viewer chart-plan scheduler terrain-store basemap-runtime bsb-chart; do
    check "$fixture" "${memcheck[@]}" "$build/$fixture-tests"
done

cell="$work/US5TESTA.000"
"$build/relief-datum-tests" --write-enc-fixture "$cell"
plotter=("$build/chartplotter" --offline --no-relief --no-basemap --prepare-jobs 2 --cache-dir "$work/cache")
for phase in cold warm; do
    check "prepare-$phase" "${memcheck[@]}" "${plotter[@]}" --prepare-only --feature-db "$work/features.sqlite" "$cell"
done

# Mesa lavapipe uses realloc(ptr, 0) to free storage. Keep all leak checks active.
check render xvfb-run -a -s '-screen 0 800x600x24 -noreset' \
    "${memcheck[@]}" --show-realloc-size-zero=no "${plotter[@]}" --size 320x240 --frames 2 "$cell"
grep -Fq 'Ready with 1 ENC cell(s)' "$logs/render.log"
grep -Fq 'Presented 2 frame(s)' "$logs/render.log"
exit "$failed"
