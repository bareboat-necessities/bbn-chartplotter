#!/usr/bin/env python3
"""Check water-gated ordinary OSM classifications in the stored chart index."""

import json
import math
from pathlib import Path
import sqlite3
import struct
import sys


POINTS = {
    "node:651": ("OpenSeaMapGeographicName", "Fixture Named Bay"),
    "node:652": ("Wreck", "Fixture Historical Wreck"),
    "node:653": ("HarbourFacility", "Fixture Ordinary Harbour"),
    "node:654": ("OpenSeaMapMooring", "Fixture Private Mooring"),
    "node:655": ("SmallCraftFacility", "Fixture Boat Rental"),
    "node:656": ("SmallCraftFacility", "Fixture Boat Storage"),
    "node:657": ("SmallCraftFacility", "Fixture Ordinary Chandlery"),
    "node:658": ("RescueStation", "Fixture Marine Rescue"),
    "node:659": ("SmallCraftFacility", "Fixture Dock Fuel"),
    "node:660": ("WindTurbine", "Fixture Offshore Wind"),
    "node:661": ("SiloTank", "Fixture Water Tower"),
    "node:662": ("HarbourFacility", "Fixture Ordinary Ferry Landing"),
    "node:663": ("SmallCraftFacility", "Fixture Slipway"),
    "node:671": ("LockBasin", "Fixture Named Lock"),
}
LINES = {
    "way:702": ("Coastline", ""),
    "way:705": ("ShorelineConstruction", "Fixture Ordinary Pier"),
    "way:706": ("Dam", "Fixture Ordinary Weir"),
    "way:707": ("CableOverhead", "Fixture Overhead Power Crossing"),
    "way:708": ("Conveyor", "Fixture Overhead Cable Car"),
    "way:709": ("SpanOpening", "Fixture Swing Bridge"),
    "way:711": ("PipelineSubmarineOnLand", "Fixture Underwater Pipeline"),
    "way:712": ("CableSubmarine", "Fixture Underwater Cable"),
    "way:713": ("River", "Fixture Named Stream"),
    "way:715": ("FerryRoute", "Fixture Ordinary Ferry Route"),
}
AREAS = {
    "way:701": ("Lake", "Fixture Restricted Lake"),
    "way:703": ("OpenSeaMapReefOrShoal", "Fixture Ordinary Reef"),
    "way:704": ("OpenSeaMapIntertidalArea", "Fixture Tidal Flat"),
    "way:714": ("RestrictedArea", "Fixture Marine Reserve"),
    "way:719": ("LandArea", "Fixture Ordinary Island"),
}
ABSENT = (
    "node:664", "node:665", "node:666", "node:667", "node:668", "node:669", "node:670", "node:672", "node:673",
    "way:710", "way:716", "way:717", "way:718",
)
FORBIDDEN = ("Hidden ", "addr:street", "contact:phone", "opening_hours", "+00 123 4567", "Mo 09:12-09:13")
CLEARANCE = "verticalClearanceFixed.verticalClearanceValue"
SOURCE_TAGS = {
    "node:654": {"mooring": "private"},
    "node:660": {"power": "generator", "generator:source": "wind", "location": "offshore"},
    "node:671": {"lock": "yes"},
    "way:703": {"natural": "reef"},
    "way:704": {"natural": "wetland", "wetland": "tidalflat"},
    "way:706": {"waterway": "weir"},
    "way:707": {"power": "line"},
    "way:708": {"aerialway": "cable_car"},
    "way:709": {"bridge": "swing", "bridge:name": "Fixture Swing Bridge"},
    "way:711": {"man_made": "pipeline", "location": "underwater"},
    "way:712": {"power": "cable", "submarine": "yes"},
    "way:714": {"boundary": "protected_area", "marine": "yes"},
    "way:715": {"route": "ferry"},
}


def geometry_type(wkb):
    assert wkb and wkb[0] in (0, 1)
    return struct.unpack_from("<I" if wkb[0] else ">I", wkb, 1)[0]


def records(db, dataset):
    rows = db.execute("""
        SELECT f.source_id, f.type, f.name, f.geometry, f.attributes, f.source_attributes
        FROM feature f JOIN feature_extent x ON x.id = f.id
        JOIN feature_text t ON t.rowid = f.id AND t.name = f.name
        JOIN dataset_record r ON r.feature_id = f.id AND r.source_id = f.source_id
        WHERE f.dataset_id = ? AND length(r.payload) > 0
    """, (dataset,))
    return {identity.removeprefix("openseamap:"): (kind, name, geom, json.loads(attrs), json.loads(source))
            for identity, kind, name, geom, attrs, source in rows}


def stored_identities(db, dataset):
    return {source_id.removeprefix("openseamap:") for source_id, in
            db.execute("SELECT source_id FROM dataset_record WHERE dataset_id = ?", (dataset,))}


def check_marine_crossings(db):
    for cell, uses_marine_water in (("local-marine-crossing", True), ("local-marine-control", False)):
        row = db.execute("SELECT id FROM dataset WHERE cell = ? AND managed = 1", (cell,)).fetchone()
        assert row is not None, cell
        dataset, = row
        features = records(db, dataset)
        identities = stored_identities(db, dataset)
        assert "node:807" in features, (cell, features.keys())
        assert identities.isdisjoint({"way:812", "way:813", "node:809"}), (cell, identities)
        if uses_marine_water:
            kind, name, geometry, _, _ = features["way:811"]
            assert (kind, name) == ("CableOverhead", "Fixture Supplemental Marine Crossing"), (kind, name)
            assert geometry_type(geometry) in {2, 5}, cell
            west, east = db.execute("SELECT west, east FROM feature WHERE dataset_id = ? AND source_id = ?",
                                    (dataset, "openseamap:way:811")).fetchone()
            assert math.isclose(west, 5.000, abs_tol=1e-8) and math.isclose(east, 5.010, abs_tol=1e-8), (west, east)
            assert features["node:808"][:2] == ("SmallCraftFacility", "Fixture Fuel 223 Metres From Water")
        else:
            assert identities.isdisjoint({"way:811", "node:808"}), (cell, identities)


def check(database):
    with sqlite3.connect(f"{database.resolve().as_uri()}?mode=ro", uri=True) as db:
        check_marine_crossings(db)
        datasets = db.execute("""
            SELECT id, source_attributes FROM dataset
            WHERE cell = 'local-ordinary' AND managed = 1 AND standard = 'OpenSeaMap/OSM'
        """).fetchall()
        assert len(datasets) == 1, datasets
        dataset, metadata = datasets[0]
        assert json.loads(metadata)["authoritativeDepthCoverage"] is False
        features = records(db, dataset)
        for expected, allowed_geometry in ((POINTS, {1}), (LINES, {2, 5}), (AREAS, {3, 6})):
            for identity, (kind, name) in expected.items():
                assert identity in features, identity
                actual_kind, actual_name, geometry, _, _ = features[identity]
                assert (actual_kind, actual_name) == (kind, name), (identity, actual_kind, actual_name)
                assert geometry_type(geometry) in allowed_geometry, identity
        excluded = stored_identities(db, dataset).intersection(ABSENT)
        assert not excluded, excluded
        for identity, required in SOURCE_TAGS.items():
            source = features[identity][4]
            assert required.items() <= source.items(), (identity, required, source)
        assert "highway" not in features["way:709"][4], features["way:709"][4]
        for identity, raw in (("way:707", "44"), ("way:708", "22"), ("way:709", "5.1")):
            assert features[identity][4].get("maxheight") == raw, (identity, features[identity][4])
        for identity in ("way:707", "way:709"):
            attributes = features[identity][3]
            assert not any("clearance" in key.lower() for key in attributes), (identity, attributes)
        aerial, aerial_source = features["way:708"][3:]
        assert aerial.get(CLEARANCE) == 16 and aerial_source.get("maxheight:marine") == "16 m", (aerial, aerial_source)
        assert aerial.get("categoryOfConveyor") == 1, aerial
        assert features["way:706"][3].get("categoryOfDam") == 1, features["way:706"][3]
        assert features["node:657"][3].get("categoryOfSmallCraftFacility") == [8], features["node:657"][3]
        assert features["node:659"][3].get("categoryOfSmallCraftFacility") == [13], features["node:659"][3]
        _, _, restriction_geometry, restrictions, restriction_source = features["way:701:restriction"]
        assert features["way:701:restriction"][0] == "RestrictedArea"
        assert restriction_geometry == features["way:701"][2] and restrictions.get("restriction") == [7], restrictions
        assert restriction_source.get("boat") == "no", restriction_source
        wreck, wreck_source = features["node:652"][3:]
        assert wreck_source.get("depth") == "8.2", wreck_source
        assert not any("depth" in key.lower() or "sounding" in key.lower() for key in wreck), wreck
        assert not any(kind in {"DepthArea", "DepthContour", "Sounding"} for kind, *_ in features.values())
        for token in FORBIDDEN:
            assert not db.execute("SELECT 1 FROM dataset_record WHERE dataset_id = ? AND instr(payload, ?) > 0",
                                  (dataset, token.encode())).fetchone(), token
            assert not db.execute("""
                SELECT 1 FROM feature_text t JOIN feature f ON f.id = t.rowid
                WHERE f.dataset_id = ? AND instr(t.name || t.attributes, ?) > 0
            """, (dataset, token)).fetchone(), token
    print(f"Checked {len(POINTS) + len(LINES) + len(AREAS) + 1} ordinary OSM features and {len(ABSENT)} exclusions")


if __name__ == "__main__":
    check(Path(sys.argv[1]))
