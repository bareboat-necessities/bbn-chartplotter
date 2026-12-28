#!/usr/bin/env bash
# Live test of the public pack catalogue. Install one small published region
# with its 3D relief and the tide stations, then use it offline and online.
set -euo pipefail
plotter=${1:-chartplotter}
root=$(mktemp -d)
trap 'rm -rf -- "$root"' EXIT
export VK_DRIVER_FILES="${VK_DRIVER_FILES:-$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)}"
test -r "$VK_DRIVER_FILES"
export SDL_VIDEODRIVER=x11
export XDG_RUNTIME_DIR="$root/runtime"
mkdir -m 700 "$XDG_RUNTIME_DIR"
region=osea-australia-east
paths=(--cache-dir "$root/cache" --packs-dir "$root/packs")
offline=(env HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 ALL_PROXY=http://127.0.0.1:1
         "$plotter" "${paths[@]}" --offline)

# Each chart region is on offer together with its relief, beside the base packs.
"$plotter" "${paths[@]}" --list-packs | tee "$root/list.log"
for id in noaa-{east,gulf,lakes-rivers,north,pacific,west} osea-australia-{east,other,west} osea-japan \
    osea-europe-{britain,finland,north-sea,norway,norway-north,southeast,southwest,straits}; do
    grep -Eq "^$id  .* [1-9][0-9]* bytes " "$root/list.log"
    grep -Eq "^$id-3d  .* [1-9][0-9]* bytes " "$root/list.log"
done
for id in world-3d world-shapes tides-currents; do grep -Eq "^$id  .* [1-9][0-9]* bytes " "$root/list.log"; done
# These two hold instructions only. The charts come from the providers.
for id in brazil-raster peru-raster; do grep -Eq "^$id  .* 0 bytes " "$root/list.log"; done

# NOAA data need consent. Nothing may be transferred before that.
code=0
"$plotter" "${paths[@]}" --download-pack noaa-lakes-rivers --with-3d < /dev/null > "$root/declined.log" 2>&1 || code=$?
test "$code" = 3
tail -n 1 "$root/declined.log" | grep -Fq -- --accept-noaa-enc
test ! -d "$root/packs/noaa-lakes-rivers"

timeout 600s "$plotter" "${paths[@]}" --download-pack "$region" --with-3d --with-tides-currents 2>&1 |
    tee "$root/install.log"
"${offline[@]}" --verify-packs | tee "$root/verify.log"
for id in "$region" "$region-3d" tides-currents; do grep -Fxq "Verified $id" "$root/verify.log"; done

# Follow the printed advice. Online and offline, the installed charts must
# appear without another download or preparation.
view=$(grep -Eom1 -- '--view=[-0-9.,]+' "$root/install.log")
show() {
    local name=$1
    shift
    timeout 150s xvfb-run -a -s '-screen 0 1280x800x24 -noreset' "$@" \
        "$view" --size 960x640 --snapshot "$root/$name.png" --profile 2>&1 | tee "$root/$name.log"
    grep -Eq 'Ready with [1-9][0-9]* ENC cell' "$root/$name.log"
    if [[ $name != alternate-first ]] && grep -Fq 'Preprocessing ' "$root/$name.log"; then
        echo 'The viewer rebuilt an installed chart' >&2
        exit 1
    fi
    test "$(od -An -N8 -tx1 "$root/$name.png" | tr -d '[:space:]')" = 89504e470d0a1a0a
}
show offline "${offline[@]}"

# A different font changes symbol positions in the atlas even with the
# same signed IHO catalogue. Build a private mesh once and reuse it.
mkdir -p "$root/alternate/portrayal"
cp "$root/cache/portrayal/Signed101_PC_2.1.0.zip" "$root/alternate/portrayal/"
cat > "$root/fonts.conf" <<'XML'
<fontconfig>
  <include>/etc/fonts/fonts.conf</include>
  <match target="pattern">
    <test name="family"><string>DejaVu Sans</string></test>
    <edit name="family" mode="assign" binding="strong"><string>DejaVu Sans Mono</string></edit>
  </match>
</fontconfig>
XML
alternate=(env FONTCONFIG_FILE="$root/fonts.conf" "$plotter" --cache-dir "$root/alternate" --packs-dir "$root/packs" --offline)
show alternate-first "${alternate[@]}"
test -d "$root/alternate/pack-portrayal"
show alternate-again "${alternate[@]}"

# A writable inventory left after clearing its generation files must not
# hide the same charts in the mounted Australia East pack.
mkdir "$root/stale"
cp -a "$root/cache/portrayal" "$root/stale/"
cp "$root/packs/$region/"*/chart-inventory.sqlite "$root/stale/"
show stale "$plotter" --cache-dir "$root/stale" --packs-dir "$root/packs" --offline
if grep -Fq 'Invalid chart generation manifest' "$root/stale.log"; then
    echo 'The viewer tried to open a missing local generation' >&2
    exit 1
fi
# A broken local provider catalogue must also fall back to the pack.
mkdir -p "$root/stale/providers/openseamap"
printf 'truncated' > "$root/stale/providers/openseamap/australia-catalog-v7.json.zst"
show damaged-catalogue "$plotter" --cache-dir "$root/stale" --packs-dir "$root/packs" --offline

# Only the pack manager and the IHO catalogue may use the network here. A view
# far from the pack must not start a download either.
downloads() {
    find "$root/cache" \( -path "$root/cache/portrayal" -o -path "$root/cache/packs" \) -prune -o -type f \
        \( -name '*.zip' -o -name '*.zst' -o -name '*.xz' -o -name '*.pack*' -o -name '*.part' -o -name '*.tif*' \
        -o -name 'catalog*' \) -print
}
"$plotter" "${paths[@]}" --packs-only --with-3d | tee "$root/current.log"
grep -Fxq 'Everything is installed and current' "$root/current.log"
show packs-only "$plotter" "${paths[@]}" --packs-only
timeout 60s xvfb-run -a -s '-screen 0 1280x800x24 -noreset' timeout --preserve-status 15s \
    "$plotter" "${paths[@]}" --packs-only --view=-74.1,40.5,-73.9,40.8 --size 640x400 || true
if downloads | grep .; then
    echo 'The viewer downloaded data other than packs' >&2
    exit 1
fi
# Losing the connection before the first online browse must not hide the
# charts. Isolate the failed refresh status from the next, connected check.
mkdir "$root/disconnected"
cp -a "$root/cache/portrayal" "$root/disconnected/"
show disconnected env HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 NO_PROXY= no_proxy= \
    "$plotter" --cache-dir "$root/disconnected" --packs-dir "$root/packs" --no-relief-auto-download
show online "$plotter" "${paths[@]}" --no-relief-auto-download
if find "$root/cache/providers/openseamap/packages" -name '*.pack*' 2>/dev/null | grep .; then
    echo 'The viewer downloaded an installed chart' >&2
    exit 1
fi
