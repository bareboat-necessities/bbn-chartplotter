#!/usr/bin/env python3
"""Check the nautical families fixture through the persisted chart indexes."""

import json
from pathlib import Path
import sqlite3
import struct
import sys
import xml.etree.ElementTree as ET


EXPECTED = {
    "node:320": ("SmallCraftFacility", "Fixture Marine Fuel", {1}, {"categoryOfSmallCraftFacility": [13]}),
    "node:321": ("SmallCraftFacility", "Fixture Ship Repair", {1}, {"categoryOfSmallCraftFacility": [5]}),
    "node:322": ("SmallCraftFacility", "Fixture Marine Supplies", {1}, {"categoryOfSmallCraftFacility": [8]}),
    "node:323": ("SmallCraftFacility", "Fixture Sanitation Dock", {1}, {"categoryOfSmallCraftFacility": [26]}),
    "node:324": ("OpenSeaMapDivingSite", "Fixture Diving Site", {1}, {}),
    "node:325": ("OpenSeaMapKayakAccess", "Fixture Kayak Access", {1}, {}),
    "node:326": ("SpecialPurposeGeneralBuoy", "Fixture Regatta Buoy", {1}, {
        "status": [7], "fixedDateRange.dateStart": "20260701", "fixedDateRange.dateEnd": "20260704",
    }),
    "node:329": ("OpenSeaMapSeamark", "Fixture Experimental Detector", {1}, {}),
    "node:330": ("LateralBuoy", "Fixture Explicit IALA B", {1}, {
        "marksNavigationalSystemOf": 2, "colour": [4], "buoyShape": 2,
    }),
    "node:331": ("OpenSeaMapSeamark", "Fixture Explicit CEVNI", {1}, {"colour": [3], "beaconShape": 1}),
    "node:332": ("CardinalBeacon", "Fixture Numbered Light Parent", {1}, {"categoryOfCardinalMark": 1}),
    "node:333": ("Topmark", "Fixture Standalone Topmark", {1}, {"topmarkDaymarkShape": 1, "colour": [2]}),
    "way:402": ("RestrictedArea", "Fixture Protected Water", {3, 6}, {
        "categoryOfRestrictedArea": [4], "restriction": [1],
    }),
    "way:403": ("FerryRoute", "Fixture Ferry Route", {2, 5}, {"categoryOfFerry": [1]}),
    "way:404": ("TrafficSeparationSchemeLanePart", "Fixture Traffic Lane", {2, 5}, {"orientationValue": 90}),
    "way:405": ("CableSubmarine", "Fixture Submarine Cable", {2, 5}, {"categoryOfCable": 1}),
    "way:406": ("PipelineSubmarineOnLand", "Fixture Submarine Pipeline", {2, 5}, {
        "categoryOfPipelinePipe": [6], "product": [3],
    }),
    "way:407": ("OpenSeaMapSeamark", "Fixture Untyped Seamark Way", {2, 5}, {}),
    "way:409": ("OpenSeaMapSeamark", "", {2, 5}, {}),
    "relation:501": ("OpenSeaMapSeamark", "Fixture Untyped Seamark Area", {3, 6}, {}),
}
COMPONENTS = {
    "light:1": ("LightAllAround", {"colour": [3], "rhythmOfLight.signalPeriod": 3,
                                  "status": [7], "fixedDateRange.dateStart": "20260702"},
                {"seamark:light:01:colour": "red", "seamark:light:01:period": "3"}),
    "light:2": ("LightAllAround", {"colour": [4]}, {"seamark:light:2:colour": "green"}),
    "topmark": ("Topmark", {"topmarkDaymarkShape": 13, "colour": [2]},
                {"seamark:topmark:shape": "2 cones, points up"}),
}
FORBIDDEN_TEXT = (
    "Excluded Fuel Address", "Excluded Chandler Shop Name", "Excluded Ordinary Fuel Station",
    "Excluded Ordinary Dock Shop", "Excluded Detector Address", "addr:street", "addr:housenumber",
    "convenience", "contact:phone", "+00 000 0000",
)


def original_tags(fixture):
    return {
        f'{item.tag}:{item.attrib["id"]}': {tag.attrib["k"]: tag.attrib["v"] for tag in item.iter("tag")}
        for item in ET.parse(fixture).getroot()
    }


def checked_components(db, dataset):
    for component, (kind, expected, tags) in COMPONENTS.items():
        identity = f"openseamap:node:332:{component}"
        rows = db.execute("""
            SELECT f.type, f.attributes, f.source_attributes
            FROM feature f JOIN feature_extent x ON x.id = f.id
            WHERE f.dataset_id = ? AND f.source_id = ? AND length(f.geometry) > 0
        """, (dataset, identity)).fetchall()
        assert len(rows) == 1, (identity, rows)
        actual_kind, attributes, source = rows[0]
        assert actual_kind == kind, (identity, actual_kind)
        assert expected.items() <= json.loads(attributes).items(), (identity, attributes)
        source = json.loads(source)
        assert tags.items() <= source.items(), (identity, source)
        assert source.get("osmVersion") == 4, (identity, source)
        timestamp = source.get("osmTimestamp", "").replace("/", "-").replace(" ", "T")
        assert timestamp.startswith("2026-07-01T12:34:56"), (identity, source)
    assert not db.execute("""
        SELECT 1 FROM dataset_record WHERE dataset_id = ? AND source_id IN (
            'openseamap:node:332:light:01', 'openseamap:node:332:light:02', 'openseamap:node:333:topmark'
        )
    """, (dataset,)).fetchone()


def check(database, fixture):
    tags = original_tags(fixture)
    with sqlite3.connect(f"{database.resolve().as_uri()}?mode=ro", uri=True) as db:
        datasets = db.execute("""
            SELECT id, source_attributes FROM dataset
            WHERE cell = 'local-families' AND standard = 'OpenSeaMap/OSM' AND managed = 1
        """).fetchall()
        assert len(datasets) == 1, datasets
        dataset, metadata = datasets[0]
        checked_components(db, dataset)
        metadata = json.loads(metadata)
        assert metadata["provider"] == "openseamap", metadata
        assert metadata["authoritativeDepthCoverage"] is False, metadata
        for identity, (kind, name, geometry_types, expected) in EXPECTED.items():
            rows = db.execute("""
                SELECT f.type, f.name, f.geometry, f.attributes, f.source_attributes, f.source_type
                FROM feature f JOIN feature_extent x ON x.id = f.id
                JOIN feature_text t ON t.rowid = f.id AND t.name = f.name
                JOIN dataset_record r ON r.feature_id = f.id AND r.source_id = f.source_id
                WHERE f.dataset_id = ? AND f.source_id = ? AND length(r.payload) > 0
            """, (dataset, f"openseamap:{identity}")).fetchall()
            assert len(rows) == 1, (identity, rows)
            actual_kind, actual_name, geometry, normalized, source, source_type = rows[0]
            assert (actual_kind, actual_name) == (kind, name), (identity, actual_kind, actual_name)
            assert geometry and geometry[0] in (0, 1), identity
            byte_order = "<" if geometry[0] else ">"
            assert struct.unpack_from(byte_order + "I", geometry, 1)[0] in geometry_types, identity
            normalized = json.loads(normalized)
            source = json.loads(source)
            for key, value in expected.items():
                assert normalized.get(key) == value, (identity, key, normalized)
            if identity == "node:331":
                assert "marksNavigationalSystemOf" not in normalized, normalized
            for key, value in tags[identity].items():
                if key.startswith("seamark:"):
                    assert source.get(key) == value, (identity, key, source)
            assert not any(key.startswith(("addr:", "contact:")) or key == "shop" for key in source), (identity, source)
            if mark := tags[identity].get("seamark:type"):
                assert source_type == f"seamark:{mark}", (identity, source_type)
            elif kind == "OpenSeaMapSeamark":
                assert source_type == "seamark:untyped", (identity, source_type)
            if identity == "node:326":
                assert source.get("osmVersion") == 3, source
                timestamp = source.get("osmTimestamp", "").replace("/", "-").replace(" ", "T")
                assert timestamp.startswith("2026-06-30T11:22:33"), source
        assert not db.execute("""
            SELECT 1 FROM feature WHERE dataset_id = ?
            AND source_id IN ('openseamap:node:327', 'openseamap:node:328')
        """, (dataset,)).fetchone()
        for token in FORBIDDEN_TEXT:
            assert not db.execute("SELECT 1 FROM dataset_record WHERE dataset_id = ? AND instr(payload, ?) > 0",
                                  (dataset, token.encode())).fetchone(), token
            assert not db.execute("""
                SELECT 1 FROM feature_text t JOIN feature f ON f.id = t.rowid
                WHERE f.dataset_id = ? AND instr(t.name || t.attributes, ?) > 0
            """, (dataset, token)).fetchone(), token
    print(f"Checked {len(EXPECTED)} nautical objects and {len(COMPONENTS)} light/topmark components")


if __name__ == "__main__":
    check(Path(sys.argv[1]), Path(sys.argv[2]))
