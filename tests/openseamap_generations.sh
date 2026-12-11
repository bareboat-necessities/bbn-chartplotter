#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?pass the chartplotter executable}")
catalogue=$(realpath "${2:?pass a prepared portrayal directory}")
query=$(dirname "$plotter")/chart-query
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export http_proxy=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1
export HTTP_PROXY=$http_proxy HTTPS_PROXY=$https_proxy ALL_PROXY=$http_proxy NO_PROXY= no_proxy=
cache=$work/cache
db=$work/features.sqlite
mkdir "$cache"
cp -a "$catalogue" "$cache/portrayal"
args=(--offline --cache-dir "$cache" --feature-db "$db")

cat > "$work/region.osm" <<'XML'
<osm version="0.6" generator="BBN test">
  <node id="101" lat="50.000" lon="7.000"/>
  <node id="102" lat="50.000" lon="7.020"/>
  <node id="103" lat="50.020" lon="7.020"/>
  <node id="104" lat="50.020" lon="7.000"/>
  <node id="105" lat="50.009" lon="7.005"/>
  <node id="106" lat="50.009" lon="7.025"/>
  <node id="110" lat="50.025" lon="7.010"><tag k="place" v="town"/><tag k="name" v="Harbour Settlement"/></node>
  <node id="111" version="1" lat="50.012" lon="7.012"><tag k="seamark:type" v="buoy_lateral"/><tag k="seamark:name" v="Original Beacon"/><tag k="seamark:buoy_lateral:category" v="port"/><tag k="seamark:buoy_lateral:colour" v="red"/><tag k="seamark:buoy_lateral:shape" v="can"/></node>
  <node id="112" lat="50.012" lon="7.014"><tag k="seamark:type" v="buoy_safe_water"/><tag k="seamark:name" v="Retired Mark"/></node>
  <node id="113" lat="50.012" lon="7.015"><tag k="shop" v="convenience"/><tag k="name" v="Excluded Shop"/><tag k="addr:street" v="Excluded Street"/></node>
  <way id="121"><nd ref="101"/><nd ref="102"/><nd ref="103"/><nd ref="104"/><nd ref="101"/><tag k="natural" v="water"/><tag k="water" v="lake"/><tag k="name" v="Fixture Lake"/></way>
  <way id="122"><nd ref="105"/><nd ref="106"/><tag k="highway" v="primary"/><tag k="bridge" v="yes"/><tag k="bridge:name" v="Fixture Bridge"/><tag k="name" v="Excluded Road"/><tag k="addr:street" v="Excluded Street"/></way>
</osm>
XML

import() { "$plotter" "${args[@]}" --import-openseamap "$1" --openseamap-id "$2"; }
prepare() { "$plotter" "${args[@]}" --prepare-cached --prepare-jobs 2 "$@"; }
search() { "$query" "$db" search "$1"; }

import "$work/region.osm" primary
prepare
search 'Harbour Settlement' | grep -q 'openseamap:node:110'
search 'Fixture Lake' | grep -q 'openseamap:way:121'
search 'Fixture Bridge' | grep -q 'openseamap:way:122'
for text in 'Excluded Street' 'Excluded Road' 'Excluded Shop'; do [[ -z $(search "$text") ]]; done
before=$(sha256sum "$db")
prepare --safety-depth 9 --safety-contour 10 --depth-shades 4 |& tee "$work/warm.log"
grep -Fq 'reused indexed generation and mesh' "$work/warm.log"
[[ $(sha256sum "$db") == "$before" ]]

sed -e 's/version="1"/version="2"/' -e 's/Original Beacon/Refreshed Beacon/' -e '/id="112"/d' \
    "$work/region.osm" > "$work/revision.osm"
import "$work/revision.osm" primary
prepare
[[ -z $(search 'Retired Mark') && -z $(search 'Original Beacon') ]]
search 'Refreshed Beacon' | grep -q 'openseamap:node:111'

import "$work/revision.osm" secondary
prepare
[[ $(search 'Refreshed Beacon' | wc -l) -eq 1 ]]
[[ $("$query" "$db" nearby 7.012 50.012 0.25 | grep -c 'openseamap:node:111') -eq 1 ]]
sed '/id="112"/d' "$work/region.osm" > "$work/older-overlap.osm"
import "$work/older-overlap.osm" old-overlap
prepare
[[ -z $(search 'Original Beacon') ]]
[[ $(search 'Refreshed Beacon' | wc -l) -eq 1 ]]
printf '<bad-input>' > "$work/corrupt.osm"
import "$work/corrupt.osm" primary
if prepare; then
    printf 'Corrupt source unexpectedly prepared\n' >&2
    exit 1
fi
[[ $(search 'Refreshed Beacon' | wc -l) -eq 1 ]]
python3 - "$db" <<'PY'
import sqlite3
import sys

with sqlite3.connect(sys.argv[1]) as db:
    assert db.execute("SELECT count(*) FROM dataset WHERE standard = 'OpenSeaMap/OSM'").fetchone()[0] >= 2
    assert db.execute("SELECT count(*) FROM feature_extent JOIN feature ON feature.id = feature_extent.id "
                      "WHERE feature.source_id = 'openseamap:way:121' AND length(geometry) > 0").fetchone()[0] >= 2
    for token in (b'Excluded Road', b'Excluded Street', b'Excluded Shop', b'addr:street'):
        assert not db.execute("SELECT 1 FROM dataset_record WHERE instr(payload, ?) > 0", (token,)).fetchone()
        assert not db.execute("SELECT 1 FROM feature_text WHERE instr(name || attributes, ?) > 0",
                              (token.decode(),)).fetchone()
PY
