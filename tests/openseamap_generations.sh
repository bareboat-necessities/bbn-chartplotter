#!/usr/bin/env bash
set -euo pipefail

plotter=$(realpath "${1:?pass the chartplotter executable}")
catalogue=$(realpath "${2:?pass a prepared portrayal directory}")
query=$(dirname "$plotter")/chart-query
test_dir=$(dirname -- "${BASH_SOURCE[0]}")
families_fixture="$test_dir/openseamap_nautical_families.osm"
ordinary_fixture="$test_dir/openseamap_ordinary_tags.osm"
marine_fixture="$test_dir/openseamap_marine_crossing.osm"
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
  <node id="114" lat="50.00012" lon="7.012"><tag k="man_made" v="lighthouse"/><tag k="building" v="yes"/><tag k="name" v="Fixture Lighthouse"/><tag k="seamark:light:colour" v="white"/><tag k="seamark:light:character" v="Fl"/><tag k="seamark:light:period" v="4"/></node>
  <node id="115" lat="50.007" lon="7.013"><tag k="seamark:type" v="beacon_lateral"/><tag k="seamark:name" v="Fixture Channel Beacon"/><tag k="seamark:beacon_lateral:category" v="starboard"/><tag k="seamark:beacon_lateral:shape" v="tower"/><tag k="seamark:beacon_lateral:colour" v="green"/></node>
  <node id="201" lat="50.02030" lon="6.99700"/><node id="202" lat="50.02030" lon="7.00800"/>
  <node id="203" lat="50.02400" lon="7.00400"/><node id="204" lat="50.02400" lon="7.00800"/>
  <node id="205" lat="50.02008" lon="7.00500"/><node id="206" lat="50.02008" lon="7.00514"/>
  <node id="207" lat="50.02019" lon="7.00514"/><node id="208" lat="50.02019" lon="7.00500"/>
  <node id="209" lat="50.02508" lon="7.00500"/><node id="210" lat="50.02508" lon="7.00514"/>
  <node id="211" lat="50.02519" lon="7.00514"/><node id="212" lat="50.02519" lon="7.00500"/>
  <node id="213" lat="50.00009" lon="7.00600"/><node id="214" lat="50.00009" lon="7.00700"/>
  <node id="215" lat="50.00100" lon="7.00700"/><node id="216" lat="50.00100" lon="7.00600"/>
  <node id="217" lat="50.007" lon="7.009"/><node id="218" lat="50.007" lon="7.013"/>
  <node id="219" lat="50.016" lon="7.013"/><node id="220" lat="50.016" lon="7.009"/>
  <way id="121"><nd ref="101"/><nd ref="102"/><nd ref="103"/><nd ref="104"/><nd ref="101"/><tag k="natural" v="water"/><tag k="water" v="lake"/><tag k="name" v="Fixture Lake"/></way>
  <way id="122"><nd ref="105"/><nd ref="106"/><tag k="highway" v="primary"/><tag k="bridge" v="yes"/><tag k="bridge:name" v="Fixture Bridge"/><tag k="name" v="Excluded Road"/><tag k="addr:street" v="Excluded Street"/></way>
  <way id="123"><nd ref="201"/><nd ref="202"/><tag k="highway" v="residential"/><tag k="name" v="Hidden Shore Street"/></way>
  <way id="124"><nd ref="203"/><nd ref="204"/><tag k="highway" v="residential"/><tag k="name" v="Distant Road"/></way>
  <way id="125"><nd ref="205"/><nd ref="206"/><nd ref="207"/><nd ref="208"/><nd ref="205"/><tag k="building" v="house"/><tag k="name" v="Hidden Shore Building"/><tag k="addr:housenumber" v="24"/></way>
  <way id="126"><nd ref="209"/><nd ref="210"/><nd ref="211"/><nd ref="212"/><nd ref="209"/><tag k="building" v="house"/><tag k="name" v="Distant Building"/></way>
  <way id="127"><nd ref="213"/><nd ref="214"/><nd ref="215"/><nd ref="216"/><nd ref="213"/><tag k="leisure" v="marina"/><tag k="building" v="roof"/><tag k="name" v="Fixture Marina"/></way>
  <way id="128"><nd ref="217"/><nd ref="218"/><nd ref="219"/><nd ref="220"/><nd ref="217"/><tag k="seamark:type" v="fairway"/><tag k="seamark:name" v="Fixture Fairway"/></way>
  <way id="129"><nd ref="217"/><nd ref="219"/><tag k="seamark:type" v="navigation_line"/><tag k="seamark:name" v="Fixture Leading Line"/><tag k="seamark:navigation_line:category" v="leading"/></way>
  <way id="130"><nd ref="218"/><nd ref="220"/><tag k="seamark:type" v="recommended_track"/><tag k="seamark:name" v="Fixture Track"/><tag k="seamark:recommended_track:category" v="fixed_marks"/><tag k="seamark:recommended_track:orientation" v="35"/></way>
</osm>
XML

import() {
    local source=$1 id=$2
    shift 2
    "$plotter" "${args[@]}" --import-openseamap "$source" --openseamap-id "$id" "$@"
}
prepare() { "$plotter" "${args[@]}" --prepare-cached --prepare-jobs 2 "$@"; }
search() { "$query" "$db" search "$1"; }
check_families() { python3 "$test_dir/check_openseamap_families.py" "$db" "$families_fixture"; }
check_ordinary() { python3 "$test_dir/check_openseamap_ordinary_tags.py" "$db"; }

import "$work/region.osm" primary
import "$families_fixture" families
import "$ordinary_fixture" ordinary
import "$marine_fixture" marine-crossing --openseamap-water "$test_dir/openseamap_marine_crossing_water.geojson"
import "$marine_fixture" marine-control
prepare
search 'Harbour Settlement' | grep -q 'openseamap:node:110'
search 'Fixture Lake' | grep -q 'openseamap:way:121'
search 'Fixture Bridge' | grep -q 'openseamap:way:122'
search 'Fixture Marina' | grep -q 'SmallCraftFacility.*openseamap:way:127'
search 'Fixture Lighthouse' | grep -q 'Landmark.*openseamap:node:114'
search 'Fixture Channel Beacon' | grep -q 'LateralBeacon.*openseamap:node:115'
search 'Fixture Fairway' | grep -q 'Fairway.*openseamap:way:128'
search 'Fixture Leading Line' | grep -q 'NavigationLine.*openseamap:way:129'
search 'Fixture Track' | grep -q 'RecommendedTrack.*openseamap:way:130'
search 'Fixture Traffic Lane' | grep -q 'TrafficSeparationSchemeLanePart.*openseamap:way:404'
search 'Fixture Regatta Buoy' | grep -q 'SpecialPurposeGeneralBuoy.*openseamap:node:326'
search 'Fixture Untyped Seamark Area' | grep -q 'OpenSeaMapSeamark.*openseamap:relation:501'
check_families
check_ordinary
status=0
"$query" "$db" nearest 9.011 51.003 0.05 --type Wreck --limit 5 > "$work/wreck.log" || status=$?
[[ $status -eq 0 || $status -eq 3 ]]
grep -F 'Fixture Historical Wreck' "$work/wreck.log"
grep -Fx $'source-attribute\tdepth\t"8.2"' "$work/wreck.log"
grep -Fx $'depth-information\tunknown' "$work/wreck.log"
for text in 'Excluded Street' 'Excluded Road' 'Excluded Shop' 'Hidden Shore Street' 'Hidden Shore Building'; do
    [[ -z $(search "$text") ]]
done
before=$(sha256sum "$db")
prepare --safety-depth 9 --safety-contour 10 --depth-shades 4 |& tee "$work/warm.log"
grep -Fq 'reused indexed generation and mesh' "$work/warm.log"
[[ $(sha256sum "$db") == "$before" ]]
"$plotter" "${args[@]}" --chart-provider openseamap --area=8.998,51.002,9.022,51.016 --prepare-only |& tee "$work/managed.log"
grep -Eq 'Ready with [1-9][0-9]* OpenSeaMap dataset\(s\)' "$work/managed.log"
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
[[ $(search 'Fixture Marina' | wc -l) -eq 1 ]]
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
check_families
check_ordinary
python3 - "$db" <<'PY'
import json
import sqlite3
import sys

with sqlite3.connect(sys.argv[1]) as db:
    unqualified = db.execute("SELECT attributes, source_attributes FROM feature "
                            "WHERE source_id = 'openseamap:node:111' AND type = 'LateralBuoy'").fetchall()
    assert unqualified
    for attributes, source in unqualified:
        assert "marksNavigationalSystemOf" not in json.loads(attributes), attributes
        assert "seamark:buoy_lateral:system" not in json.loads(source), source
    assert db.execute("SELECT count(*) FROM dataset WHERE standard = 'OpenSeaMap/OSM'").fetchone()[0] >= 2
    assert db.execute("SELECT count(*) FROM feature_extent JOIN feature ON feature.id = feature_extent.id "
                      "WHERE feature.source_id = 'openseamap:way:121' AND length(geometry) > 0").fetchone()[0] >= 2
    roads = db.execute("SELECT west, east, name FROM feature WHERE source_id = 'openseamap:way:123' "
                       "AND type = 'OpenSeaMapShorelineRoad'").fetchall()
    assert roads and all(6.999 <= west < east and not name for west, east, name in roads), roads
    assert db.execute("SELECT 1 FROM feature WHERE source_id = 'openseamap:way:125' "
                      "AND type = 'OpenSeaMapShorelineBuilding' AND name = '' AND length(geometry) > 0").fetchone()
    assert not db.execute("SELECT 1 FROM feature WHERE source_id IN ('openseamap:way:124','openseamap:way:126')").fetchone()
    assert db.execute("SELECT 1 FROM feature WHERE source_id = 'openseamap:way:127' AND type = 'SmallCraftFacility' "
                      "AND name = 'Fixture Marina' AND json_extract(source_attributes, '$.building') IS NULL "
                      "AND length(geometry) > 0").fetchone()
    assert db.execute("SELECT 1 FROM feature WHERE source_id = 'openseamap:node:114' AND type = 'Landmark' "
                      "AND json_extract(source_attributes, '$.building') IS NULL AND length(geometry) > 0").fetchone()
    for token in (b'Excluded Road', b'Excluded Street', b'Excluded Shop', b'Hidden Shore Street',
                  b'Hidden Shore Building', b'addr:street', b'addr:housenumber'):
        assert not db.execute("SELECT 1 FROM dataset_record WHERE instr(payload, ?) > 0", (token,)).fetchone()
        assert not db.execute("SELECT 1 FROM feature_text WHERE instr(name || attributes, ?) > 0",
                              (token.decode(),)).fetchone()
PY
