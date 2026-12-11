#!/usr/bin/env python3
"""Exercise a prepared Inland ENC feature database and record query evidence."""

import argparse
import hashlib
import json
from pathlib import Path
import sqlite3
import subprocess


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run_query(args, output, command, *parameters, allowed_status=(0,)):
    invocation = [str(args.query), str(args.database), command, *parameters]
    result = subprocess.run(invocation, capture_output=True, text=True, timeout=60, check=False)
    (output / f"{command}.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    require(result.returncode in allowed_status and not result.stderr,
            f"{command} failed ({result.returncode}). See {output / f'{command}.log'}")
    return result.stdout.splitlines()


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def check_database(args, identifiers):
    with sqlite3.connect(f"{args.database.resolve().as_uri()}?mode=ro", uri=True) as database:
        database.row_factory = sqlite3.Row
        inventory = args.inventory.resolve().as_uri() + "?mode=ro"
        database.execute("ATTACH DATABASE ? AS inventory", (inventory,))
        bound, = database.execute("SELECT path FROM generation_inventory_path").fetchone()
        require(Path(bound) == args.inventory.resolve(), "Feature database belongs to a different inventory")
        database.execute("""
            CREATE TEMP VIEW active_inland AS
            SELECT d.*, h.identity, r.generation_manifest
            FROM dataset d JOIN inventory.revision r USING (source, member, fingerprint)
            JOIN inventory.head h ON h.active = r.id
            WHERE h.collection = 'installed' AND d.managed = 1
        """)
        generations = [dict(row) for row in database.execute("""
            SELECT d.id, d.identity, d.cell, d.edition, d.update_number, d.fingerprint, d.source,
                d.generation_manifest, d.producer, d.standard, m.record_count,
                (SELECT count(*) FROM dataset_record r WHERE r.dataset_id = d.id) AS stored_records,
                (SELECT count(*) FROM feature f WHERE f.dataset_id = d.id) AS searchable_features,
                (SELECT count(*) FROM feature f JOIN feature_extent x ON x.id = f.id
                   WHERE f.dataset_id = d.id AND length(f.geometry) > 0) AS spatial_features
            FROM active_inland d JOIN dataset_model m ON m.dataset_id = d.id
            WHERE d.identity GLOB ? ORDER BY d.identity
        """, (f"{args.provider}:*",))]
        active = database.execute("""
            SELECT count(*) FROM inventory.head WHERE collection = 'installed' AND identity GLOB ?
        """, (f"{args.provider}:*",)).fetchone()[0]
        require(len(generations) == active > 0, f"Missing indexed active generations for {args.provider}")
        for generation in generations:
            require(generation["stored_records"] == generation["record_count"] > 0 and
                    generation["spatial_features"] > 0, f"Incomplete dataset {generation}")
            bundle = args.inventory.resolve().parent / "dataset-generations" / generation["fingerprint"]
            source = bundle / "source" / Path(generation["source"]).name
            require(source.is_file(), f"Missing source package {source}")
            generation["package"] = source.name
            generation["package_sha256"] = digest(source)
            manifest = args.inventory.resolve().parent / generation["generation_manifest"]
            require(manifest.is_file(), "Missing generation manifest")

        objects = []
        for source_id in sorted(identifiers):
            for row in database.execute("""
                SELECT d.cell, f.type, f.source_type, f.source_id, f.name, f.attributes,
                    f.source_attributes, length(f.geometry) AS geometry_bytes, length(r.payload) AS payload_bytes,
                    f.west, f.south, f.east, f.north
                FROM active_inland d JOIN feature f ON f.dataset_id = d.id
                JOIN dataset_record r ON r.feature_id = f.id AND r.dataset_id = d.id
                JOIN feature_extent x ON x.id = f.id JOIN feature_text t ON t.rowid = f.id
                WHERE d.identity GLOB ? AND f.source_id = ? AND r.source_id = f.source_id
                    AND length(f.geometry) > 0 AND length(r.payload) > 0
                    AND t.name = f.name AND t.name <> ''
                ORDER BY d.cell, f.id
            """, (f"{args.provider}:*", source_id)):
                item = dict(row)
                item["attributes"] = json.loads(item["attributes"])
                item["source_attributes"] = json.loads(item["source_attributes"])
                if (item["attributes"] and str(item["source_attributes"].get("LNAM")) == source_id and
                        args.attribute in item["source_attributes"]):
                    objects.append(item)
        require(objects, "No inspected object has indexed geometry, record payload, and the expected source attributes")
        mappings = [dict(row) for row in database.execute("""
            SELECT r.source_type, r.type, r.conversion, count(*) AS records
            FROM active_inland d JOIN dataset_record r ON r.dataset_id = d.id
            WHERE d.identity GLOB ? AND r.record_kind = 0 AND r.conversion <> ''
            GROUP BY r.source_type, r.type, r.conversion ORDER BY r.source_type, r.type, r.conversion
        """, (f"{args.provider}:*",))]
    return generations, objects, mappings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("query", type=Path)
    parser.add_argument("database", type=Path)
    parser.add_argument("inventory", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("provider", choices=("elwis", "usace"))
    parser.add_argument("search")
    parser.add_argument("type")
    parser.add_argument("point", help="WGS84 LON,LAT near the object")
    parser.add_argument("attribute", help="Expected source attribute on the object")
    args = parser.parse_args()
    args.output.mkdir(exist_ok=True)
    longitude, latitude = args.point.split(",")
    require(args.database.is_file(), f"No feature data at {args.database}")
    search = run_query(args, args.output, "search", args.search, args.type)
    nearby = run_query(args, args.output, "nearby", longitude, latitude, "0.25", args.type)
    # Status 3 reports partial chart coverage/semantics alongside the returned
    # records. Preserve the issues in the log and require the actual object.
    inspection = run_query(args, args.output, "nearest", longitude, latitude, "0.25", "--type", args.type,
                           "--limit", "50", "--all-pages", allowed_status=(0, 3))
    inspected = set()
    current = None
    for line in inspection:
        if line.startswith("object\t"):
            current = line.rsplit("\t", 1)[-1]
        elif current and line.startswith(f"source-attribute\t{args.attribute}\t"):
            inspected.add(current)
    identifiers = (set(line.rsplit("\t", 1)[-1] for line in search) &
                   set(line.rsplit("\t", 1)[-1] for line in nearby) & inspected)
    require(identifiers, f"The spatial, text and inspection queries did not agree on {args.search!r}")
    generations, objects, mappings = check_database(args, identifiers)
    evidence = {"feature_database_sha256": digest(args.database), "generations": generations,
                "objects": objects, "mapping_counts": mappings}
    (args.output / "evidence.json").write_text(json.dumps(evidence, indent=2, ensure_ascii=False) + "\n",
                                              encoding="utf-8")
    print(f"{args.provider}: {len(generations)} indexed active generation(s), "
          f"{sum(cell['spatial_features'] for cell in generations)} spatial features; "
          f"{', '.join(sorted({obj['name'] for obj in objects}))}")


if __name__ == "__main__":
    main()
