#!/usr/bin/env python3
"""Compare native Vulkan and JOSM/OpenSeaMap from the same pinned OSM extracts."""

import argparse
import gzip
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import shutil
import sqlite3
import tarfile
from tempfile import TemporaryDirectory
import time
import zipfile

from PIL import Image, ImageChops, ImageDraw

from compare_native_portrayal import (
    Area, EARTH_RADIUS, SIZE, capture, compose, coordinate_list, download, read_png, run, sha256, snapshot_bounds,
)


TOOLS = Path(__file__).resolve().parent
FIXTURES = TOOLS / "fixtures" / "openseamap"
JOSM_URL = "https://josm.openstreetmap.de/download/josm-snapshot-19700.jar"
JOSM_HASH = "b35f7a1933266b931abd9bece07d3c2ec49a267af471aea5e70b0ad09c2dee46"
STYLE_REVISION = "db044b03a59beff4cf9b9b5ce54acce15bf126d6"
STYLE_URL = f"https://codeload.github.com/OpenSeaMap/josm/tar.gz/{STYLE_REVISION}"
STYLE_HASH = "3c55ef22720a2a86dfeac4b89904418e3decce47f8ad3323e5a16423c267dece"
UNKNOWN_DEPTH_DAY_RGB = (189, 223, 242)
SURVEY_PATTERN = "PRTSUR01"
SURVEY_PATTERN_SYMBOL = "PRTSUR01P"
SURVEY_PATTERN_DAY_RGB = (108, 163, 197)
CATALOGUE_SOURCE_COMMIT = "05063500e898544c90078ab78a61efc72b7e62f3"
CATALOGUE_SOURCE_SHA256 = "dba87e1a54bebf2d23bdeca7db0601416cf5978faefef57c87bb5b16b9604112"
NATIVE_PROFILE = (
    "--offline", "--chart-provider", "openseamap", "--palette", "day", "--symbols", "traditional",
    "--no-relief", "--prefetch-nm", "0",
)


def verify_hash(file, expected):
    if sha256(file) != expected:
        raise RuntimeError(f"SHA-256 does not match the pinned revision of {file.name}")


def survey_pattern_catalogue(catalogue):
    assets = {
        "area_fill": f"/PortrayalCatalog/AreaFills/{SURVEY_PATTERN}.xml",
        "glyph": f"/PortrayalCatalog/Symbols/{SURVEY_PATTERN_SYMBOL}.svg",
    }

    def asset_hashes(archive):
        result = {}
        for kind, suffix in assets.items():
            matches = [name for name in archive.namelist() if name.replace("\\", "/").endswith(suffix)]
            if len(matches) != 1:
                raise RuntimeError(f"Expected one S-101 asset ending in {suffix}")
            path = matches[0]
            result[kind] = {"member": path, "sha256": hashlib.sha256(archive.read(path)).hexdigest()}
        return result

    digest = sha256(catalogue)
    with zipfile.ZipFile(catalogue) as wrapper:
        if digest == CATALOGUE_SOURCE_SHA256:
            provenance = {
                "format": "IHO source archive",
                "source_commit": CATALOGUE_SOURCE_COMMIT,
                "url": f"https://codeload.github.com/iho-ohi/S-101_Portrayal-Catalogue/zip/{CATALOGUE_SOURCE_COMMIT}",
            }
            hashes = asset_hashes(wrapper)
        else:
            members = [name for name in wrapper.namelist() if name.lower().endswith(".zip")]
            if len(members) != 1:
                raise RuntimeError("Expected one inner ZIP in the signed S-101 portrayal catalogue")
            provenance = {"format": "IHO signed registry bundle", "inner_archive": members[0]}
            with zipfile.ZipFile(io.BytesIO(wrapper.read(members[0]))) as archive:
                hashes = asset_hashes(archive)
    provenance["sha256"] = digest
    return {"pattern": SURVEY_PATTERN, "symbol": SURVEY_PATTERN_SYMBOL,
            "catalogue": provenance, "catalogue_assets": hashes}


def survey_pattern_pixels(native, case_id):
    base = UNKNOWN_DEPTH_DAY_RGB
    ink = SURVEY_PATTERN_DAY_RGB
    pixels = native.load()
    width, height = native.size
    on_water = 0
    occupied = set()
    for y in range(2, height - 2):
        for x in range(2, width - 2):
            red, green, blue = pixels[x, y]
            if not ink[0] - 2 <= red <= base[0] - 12:
                continue
            # Texture filtering blends antialiased glyph edges with the water palette.
            opacity = (base[0] - red) / (base[0] - ink[0])
            if (abs(green - (base[1] - opacity * (base[1] - ink[1]))) > 2 or
                    abs(blue - (base[2] - opacity * (base[2] - ink[2]))) > 2):
                continue
            if base not in (pixels[x - 2, y], pixels[x + 2, y], pixels[x, y - 2], pixels[x, y + 2]):
                continue
            on_water += 1
            occupied.add((x // 96, y // 96))
    if on_water < 64 or len(occupied) < 3:
        raise RuntimeError(f"The native {case_id} view lacks repeated {SURVEY_PATTERN} ink over light blue water")
    return {"day_rgb": ink, "ink_pixels_adjacent_to_water": on_water, "occupied_96px_blocks": len(occupied)}


def renderer(cache, logs):
    cache.mkdir(exist_ok=True, parents=True)
    jar = cache / "josm-19700.jar"
    tar = cache / f"openseamap-josm-{STYLE_REVISION}.tar.gz"
    for path, url, checksum in ((jar, JOSM_URL, JOSM_HASH), (tar, STYLE_URL, STYLE_HASH)):
        if not path.is_file():
            download(url, path, logs / f"download-{path.name}.log")
        verify_hash(path, checksum)
    with tarfile.open(tar) as archive:
        archive.extractall(cache, filter="data")
    style_dir = cache / f"josm-{STYLE_REVISION}"
    upstream = style_dir / "INT1_Seamark.mapcss"
    local = style_dir / "INT1_Seamark_local.mapcss"
    local.write_text(re.sub(r"https?://raw\.githubusercontent\.com/OpenSeaMap/josm/master/", "",
                            upstream.read_text(encoding="utf-8")), encoding="utf-8")
    # Keep the upstream symbol artwork for combinations without their own SVG.
    icons = style_dir / "icons" / "svg" / "Q"
    icon_aliases = {
        "buoyant/red_green_red.svg": "buoyant/horizontal/red_green_red.svg",
        "pole/generic.svg": "stake/black.svg",
        "pole/red.svg": "stake/red.svg",
        "pole/yellow.svg": "stake/yellow.svg",
        "tower/horizontal/red.svg": "tower/red.svg",
        "tower/horizontal/green.svg": "tower/green.svg",
        "Q9/board/vertical/generic.svg": "Q9/board/generic.svg",
        "Q126/generic/no_wash;speed_limit.svg": "Q126/generic.svg",
    }
    for alias, original in icon_aliases.items():
        destination = icons / alias
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(icons / original, destination)
    with zipfile.ZipFile(jar) as archive:
        standard = archive.read("styles/standard/elemstyles.mapcss").decode("utf-8")
    base_style = style_dir / "josm-standard-mapcss-local.mapcss"
    # Retain JOSM's street-label style at the fixed comparison scale as well as at close zoom.
    base_style.write_text(re.sub(r'way\|z18-(.*setting\("highway_labels"\))', r'way|z16-\1', standard),
                          encoding="utf-8")
    fonts = Path("/usr/share/fonts/truetype/dejavu")
    font_files = sorted(fonts.glob("DejaVu*.ttf"))
    if not font_files:
        raise RuntimeError(f"No DejaVu fonts in {fonts}")
    java = ["java", "-Djava.awt.headless=true", f"-Dsun.java2d.fontpath={fonts}", "-Duser.language=en",
            "--class-path", jar, TOOLS / "RenderOsmReference.java"]
    description = {
        "engine": "JOSM RenderingHelper headless map painter",
        "josm_revision": 19700, "josm_url": JOSM_URL, "josm_jar_sha256": JOSM_HASH,
        "java_version": run(["java", "-version"], logs / "java-version.log").splitlines()[1:],
        "style": "JOSM standard OSM map paint with street labels and OpenSeaMap INT-1 seamarks",
        "seamark_style_revision": STYLE_REVISION, "seamark_style_url": STYLE_URL,
        "seamark_style_archive_sha256": STYLE_HASH, "seamark_style_sha256": sha256(upstream),
        "localized_seamark_style_sha256": sha256(local),
        "base_style_sha256": sha256(base_style),
        "base_style_changes": "Use standard JOSM street labels starting at z16 instead of z18",
        "local_style_changes": "Use pinned local asset paths and upstream icon aliases for missing combinations",
        "seamark_icon_aliases": icon_aliases,
        "font_set": {font.name: sha256(font) for font in font_files},
    }
    if os.environ.get("GITHUB_ACTIONS") == "true":
        package_log = run(["dpkg-query", "--show", "fonts-dejavu-core"], logs / "font-version.log")
        description["font_package_version"] = package_log.splitlines()[-1]
    return java, (local, base_style), description


def snapshot_sources(case, sources):
    xml = sources / f"{case['id']}.osm"
    with gzip.open(FIXTURES / case["archive"], "rb") as compressed, xml.open("wb") as output:
        shutil.copyfileobj(compressed, output)
    verify_hash(xml, case["sha256"])
    surfaces = {}
    for kind in ("land", "water"):
        if "complementary_surfaces" not in case:
            break
        config = case["complementary_surfaces"][kind]
        path = sources / config["path"]
        shutil.copyfile(FIXTURES / config["path"], path)
        verify_hash(path, config["sha256"])
        surfaces[kind] = path
    return xml, surfaces


def reference_background(extent, surfaces):
    west, south, east, north = extent
    width, height = SIZE
    result = Image.new("RGBA", SIZE, "#252630")

    def pixel(coordinate):
        lon, lat = map(math.radians, coordinate[:2])
        x, y = EARTH_RADIUS * lon, EARTH_RADIUS * math.asinh(math.tan(lat))
        return (x - west) * width / (east - west), (north - y) * height / (north - south)

    for kind, colour in (("land", "#252630"), ("water", "#395e79")):
        if kind not in surfaces:
            continue
        mask = Image.new("1", SIZE)
        draw = ImageDraw.Draw(mask)
        data = json.loads(surfaces[kind].read_text(encoding="utf-8"))
        for feature in data["features"]:
            geometry = feature["geometry"]
            polygons = geometry["coordinates"]
            if geometry["type"] == "Polygon":
                polygons = [polygons]
            elif geometry["type"] != "MultiPolygon":
                raise RuntimeError(f"Expected polygonal reference surface in {surfaces[kind]}")
            for exterior, *holes in polygons:
                draw.polygon([pixel(coordinate) for coordinate in exterior], fill=1)
                for hole in holes:
                    draw.polygon([pixel(coordinate) for coordinate in hole], fill=0)
        result.paste(colour, mask=mask)
    return result


def audit_database(database, case, cell, lonlat, expected_policy):
    # Use a fresh read-only connection after the separate offline viewer process exits.
    with sqlite3.connect(f"{database.as_uri()}?mode=ro", uri=True) as db:
        db.execute("ATTACH DATABASE ? AS inventory", (f"{database.with_name('chart-inventory.sqlite').as_uri()}?mode=ro",))
        generations = db.execute("""
            SELECT d.id, d.cell, d.fingerprint, d.standard, json_extract(d.source_attributes, '$.filterPolicy')
            FROM dataset d
            JOIN inventory.revision r ON r.source = d.source AND r.member = d.member AND r.fingerprint = d.fingerprint
            JOIN inventory.head h ON h.collection = 'installed' AND h.active = r.id
            WHERE d.standard = 'OpenSeaMap/OSM' AND d.cell = ?
        """, (cell,)).fetchall()
        if len(generations) != 1:
            raise RuntimeError(f"Expected one active generation for {cell} in {database}")
        dataset, _, _, _, policy = generations[0]
        counts = dict(db.execute("""
            SELECT type, count(*) FROM feature WHERE dataset_id = ? GROUP BY type ORDER BY type
        """, (dataset,)))
        spatial = db.execute("""
            SELECT count(*) FROM feature f JOIN feature_extent e ON e.id = f.id
            WHERE f.dataset_id = ? AND f.source_id GLOB 'openseamap:*' AND length(f.geometry) > 0
              AND e.east >= ? AND e.north >= ? AND e.west <= ? AND e.south <= ?
        """, (dataset, *lonlat)).fetchone()[0]
        if not spatial:
            raise RuntimeError(f"No indexed OpenSeaMap geometry for {case['id']} in {database}")
        if policy != expected_policy:
            raise RuntimeError(f"Expected filter policy {expected_policy} for {case['id']}, found {policy}")
        objects = {}
        for source_id, feature_type in case["required_objects"].items():
            rows = db.execute("""
                SELECT f.type, length(f.geometry) FROM feature f JOIN feature_extent e ON e.id = f.id
                WHERE f.dataset_id = ? AND f.source_id = ? AND f.type = ? AND length(f.geometry) > 0
                  AND e.east >= ? AND e.north >= ? AND e.west <= ? AND e.south <= ?
            """, (dataset, source_id, feature_type, *lonlat)).fetchall()
            if len(rows) != 1:
                raise RuntimeError(f"Expected one {feature_type} record with source ID {source_id} in the view")
            objects[source_id] = {"type": feature_type, "geometry_bytes": rows[0][1]}
        source_tags = case.get("required_source_tags", {})
        for source_id, expected in source_tags.items():
            row = db.execute("""
                SELECT f.source_attributes, r.payload FROM feature f JOIN dataset_record r ON r.feature_id = f.id
                WHERE f.dataset_id = ? AND f.source_id = ?
            """, (dataset, source_id)).fetchone()
            if row is None:
                raise RuntimeError(f"Missing source record for {source_id}")
            attributes, payload = row
            original = json.loads(attributes)
            for key, value in expected.items():
                if original.get(key) != value or key.encode() not in payload or value.encode() not in payload:
                    raise RuntimeError(f"Expected original {key} in the persisted source record {source_id}")
        accepted = {}
        for name in case["accepted_names"]:
            rows = db.execute("""
                SELECT f.source_id, f.type FROM feature f JOIN feature_extent e ON e.id = f.id
                JOIN feature_text t ON t.rowid = f.id
                WHERE f.dataset_id = ? AND f.name = ? AND feature_text MATCH ? AND length(f.geometry) > 0
                  AND e.east >= ? AND e.north >= ? AND e.west <= ? AND e.south <= ?
                ORDER BY f.source_id
            """, (dataset, name, f'"{name}"', *lonlat)).fetchall()
            if not rows:
                raise RuntimeError(f"Expected indexed geographical name or nautical structure {name!r}")
            accepted[name] = rows
        water_names = {}
        for name, feature_type in case["water_body_names"].items():
            records = [source_id for source_id, kind in accepted[name] if kind == feature_type]
            if not records:
                raise RuntimeError(f"Expected water-body name {name!r} on an indexed {feature_type} feature")
            water_names[name] = records
        for excluded in case["excluded_names"]:
            if db.execute("""
                SELECT count(*) FROM feature f JOIN feature_text t ON t.rowid = f.id
                WHERE f.dataset_id = ? AND feature_text MATCH ?
            """, (dataset, f'"{excluded}"')).fetchone()[0]:
                raise RuntimeError(f"Excluded source name {excluded!r} reached the full-text index")
        for term in [*case["excluded_names"], "addr:street", "addr:housenumber", "highway", "building:levels"]:
            # Seamark category values can mention 'highway'; reject the key only in JSON attributes.
            key_or_name = f'"{term}"' if term == "highway" else term
            if db.execute("""
                SELECT count(*) FROM feature WHERE dataset_id = ? AND
                    (instr(name, ?) OR instr(attributes, ?) OR instr(source_attributes, ?))
            """, (dataset, key_or_name, key_or_name, key_or_name)).fetchone()[0]:
                raise RuntimeError(f"Excluded text {term!r} reached normalized feature storage")
            serialized = term.encode()
            if term == "highway":
                # Feature-model strings use an eight-byte little-endian length prefix.
                serialized = len(serialized).to_bytes(8, "little") + serialized
            if db.execute("SELECT count(*) FROM dataset_record WHERE dataset_id = ? AND instr(payload, ?)",
                          (dataset, sqlite3.Binary(serialized))).fetchone()[0]:
                raise RuntimeError(f"Excluded text {term!r} reached a serialized source record")
        context = audit_shoreline_context(db, dataset, case, lonlat)
    return {"features_by_type": counts, "in_view_indexed_geometries": spatial,
            "feature_store_generations": [row[1:4] for row in generations], "ingestion_filter_version": policy,
            "accepted_names": accepted, "water_body_names": water_names,
            "excluded_names": case["excluded_names"], "required_objects": objects,
            "retained_source_tags": source_tags,
            "shoreline_context": context}


def audit_shoreline_context(db, dataset, case, lonlat):
    expected = case.get("shoreline_context", {})
    retained = {}
    allowed_geometry = {"OpenSeaMapShorelineRoad": (2, 5), "OpenSeaMapShorelineBuilding": (3, 6)}
    for source_id, feature_type in expected.get("nearby", {}).items():
        rows = db.execute("""
            SELECT f.geometry, f.name, f.attributes, f.source_attributes, t.name, t.attributes
            FROM feature f JOIN feature_extent e ON e.id = f.id JOIN feature_text t ON t.rowid = f.id
            WHERE f.dataset_id = ? AND f.source_id = ? AND f.type = ? AND length(f.geometry) > 5
              AND e.east >= ? AND e.north >= ? AND e.west <= ? AND e.south <= ?
        """, (dataset, source_id, feature_type, *lonlat)).fetchall()
        if len(rows) != 1:
            raise RuntimeError(f"Expected one {feature_type} geometry for {source_id} within the matched view")
        geometry, name, attributes, source_attributes, indexed_name, indexed_attributes = rows[0]
        byte_order = "little" if geometry[0] else "big"
        geometry_type = int.from_bytes(geometry[1:5], byte_order)
        if geometry_type not in allowed_geometry[feature_type]:
            raise RuntimeError(f"Unexpected geometry type {geometry_type} for shoreline context object {source_id}")
        if (name or indexed_name or json.loads(attributes) or
                set(json.loads(source_attributes)) - {"osmVersion", "osmTimestamp"} or
                indexed_attributes != f"{attributes} {source_attributes}"):
            raise RuntimeError(f"Shoreline context record {source_id} retained unexpected metadata")
        retained[source_id] = {"type": feature_type, "wkb_type": geometry_type, "geometry_bytes": len(geometry)}
    outside = expected.get("outside", [])
    for source_id in outside:
        if any(db.execute(f"SELECT 1 FROM {table} WHERE dataset_id = ? AND source_id = ? LIMIT 1",
                          (dataset, source_id)).fetchone()
               for table in ("feature", "dataset_record")):
            raise RuntimeError(f"Distant shore context object {source_id} reached the feature database")
    return {"retained_geometry_only": retained, "discarded_distant_objects": outside}


def prepared_meshes(cache):
    files = {}
    for path in cache.rglob("*.mesh"):
        details = path.stat()
        files[str(path.relative_to(cache))] = (details.st_size, details.st_mtime_ns)
    if not files:
        raise RuntimeError(f"No prepared rendering mesh in {cache}")
    return files


def compare_case(case, viewer, output, cache, catalogue, java, styles, expected_policy=None):
    name = case["id"]
    area = Area(name, case["title"], **case["camera"])
    requested, lonlat = area.viewport()
    log_dir = output / "logs"
    target = output / "openseamap"
    xml, surfaces = snapshot_sources(case, output / "sources")
    native_path = target / f"{name}-native.png"
    reference_path = target / f"{name}-reference.png"
    comparison_path = target / f"{name}-comparison.png"
    area_cache = cache / "cases" / name
    input_cache = area_cache / "comparison-input"
    input_cache.mkdir(parents=True, exist_ok=True)
    sources = [(xml, case["sha256"])]
    sources.extend((path, case["complementary_surfaces"][kind]["sha256"]) for kind, path in surfaces.items())
    # The import uses the canonical source path in its provenance fingerprint.
    # Keep it stable when writing results into a new artifact directory.
    with TemporaryDirectory(dir=input_cache) as staging:
        for archived, expected in sources:
            saved = input_cache / archived.name
            if saved.is_file() and sha256(saved) == expected:
                continue
            pending = Path(staging) / archived.name
            shutil.copyfile(archived, pending)
            pending.replace(saved)
    dataset_name = f"comparison-{name}"
    database = area_cache / "features.sqlite"
    base = [viewer, "--cache-dir", area_cache]
    viewer_command = [*base, "--catalogue", catalogue]
    acquisition = [*base, "--offline", "--import-openseamap", input_cache / xml.name,
                   "--openseamap-id", dataset_name]
    for kind, surface in surfaces.items():
        acquisition.extend([f"--openseamap-{kind}", input_cache / surface.name])
    prepare = [*viewer_command, "--offline", "--prepare-jobs", "8", "--prepare-cached"]
    timings = {}
    for stage, command in (("cache_local_extract", acquisition), ("cold_preparation", prepare)):
        started = time.monotonic()
        stage_log = run(command, log_dir / f"{name}-{stage}.log")
        timings[f"{stage}_seconds"] = round(time.monotonic() - started, 3)
    decode_metrics = re.search(r"retained_attributes=(\d+) discarded_attributes=(\d+) "
                               r"approximate_peak_scratch_bytes=(\d+)", stage_log)
    if decode_metrics:
        retained, discarded, scratch = map(int, decode_metrics.groups())
        timings.update(retained_attributes=retained, discarded_attributes=discarded,
                       decoder_peak_scratch_bytes=scratch)
    classes = re.findall(r"^OpenSeaMap filter (\S+) retained=(\d+) discarded=(\d+)$", stage_log, flags=re.MULTILINE)
    timings["ingestion_filter_counts_by_class"] = {
        category: {"retained": int(retained), "discarded": int(discarded)} for category, retained, discarded in classes
    }
    meshes = prepared_meshes(area_cache)
    timings["prepared_mesh_bytes"] = sum(bytes_and_mtime[0] for bytes_and_mtime in meshes.values())
    started = time.monotonic()
    warm_log = run(prepare, log_dir / f"{name}-warm_preparation.log")
    timings["warm_preparation_seconds"] = round(time.monotonic() - started, 3)
    if "Decoding OpenSeaMap" in warm_log or prepared_meshes(area_cache) != meshes:
        raise RuntimeError(f"Warm preparation rebuilt the cached OpenSeaMap generation for {name}")
    view = [*NATIVE_PROFILE, "--area", coordinate_list(lonlat), "--view", coordinate_list(lonlat)]
    native, native_log = capture(viewer_command, native_path, log_dir / f"{name}-vulkan.log", None,
                                 view, chart_label="OpenSeaMap dataset")
    if (os.environ.get("VK_LOADER_DEBUG") == "layer" and
            'Inserted device layer "VK_LAYER_KHRONOS_validation"' not in native_log):
        raise RuntimeError(f"Khronos Vulkan validation layer was not loaded for {name}")
    palette_pixels = {rgb: count for count, rgb in native.getcolors(SIZE[0] * SIZE[1])}
    water_pixels = palette_pixels.get(UNKNOWN_DEPTH_DAY_RGB, 0)
    if water_pixels < 1024:
        raise RuntimeError(f"Too little light blue unknown-depth water in the native {name} view")
    pattern_pixels = survey_pattern_pixels(native, name)
    effective = snapshot_bounds(native_log, requested)
    if "Decoding OpenSeaMap" in native_log or prepared_meshes(area_cache) != meshes:
        raise RuntimeError(f"Offline viewing rebuilt the cached OpenSeaMap generation for {name}")
    audit = audit_database(database, case, f"local-{dataset_name}", lonlat, expected_policy)
    (log_dir / f"{name}-feature-audit.json").write_text(json.dumps(audit, indent=2, ensure_ascii=False) + "\n",
                                                      encoding="utf-8")

    transparent = log_dir / f"{name}-josm-source.png"
    nautical_style, base_style = styles
    reference_command = [*java, xml, transparent, nautical_style, coordinate_list(requested), *SIZE, base_style]
    reference_log = run(reference_command, log_dir / f"{name}-josm.log")
    reference_extent = snapshot_bounds(reference_log.replace("Reference EPSG:3857", "Snapshot EPSG:3857"), effective)
    with Image.open(transparent) as original:
        if original.format != "PNG" or original.size != SIZE or original.mode != "RGBA" or \
                original.getchannel("A").getextrema()[1] == 0:
            raise RuntimeError(f"JOSM produced a blank or invalid source image for {name}")
        background = reference_background(reference_extent, surfaces)
        Image.alpha_composite(background, original).convert("RGB").save(reference_path)
    reference = read_png(reference_path)
    if ImageChops.difference(native, reference).getbbox() is None:
        raise RuntimeError(f"{area.title} native and reference images are identical")
    compose(area, native, reference, effective, case["source_url"], comparison_path, "JOSM + OpenSeaMap INT-1",
            native_title="BBN Chartplotter Vulkan • community data", footer=(
                "© OpenStreetMap contributors · ODbL 1.0. Darker blue PRTSUR01 marks water with unknown depths. "
                "The reference preserves named OSM streets."
            ))
    return {
        **case, "archived_input": str(xml.relative_to(output)), "crs": "EPSG:3857", "image_size": SIZE,
        "cached_ingestion_sources": {str(archived.relative_to(output)): str(input_cache / archived.name)
                                     for archived, _ in sources},
        "camera_rotation_and_tilt_degrees": [0, 0], "requested_view_epsg_4326": lonlat,
        "requested_bbox_epsg_3857": requested, "native_bbox_epsg_3857": effective,
        "reference_bbox_epsg_3857": reference_extent,
        "effective_projected_metres_per_pixel": (effective[2] - effective[0]) / SIZE[0],
        "native_water": {"depth_status": "unknown", "day_rgb": UNKNOWN_DEPTH_DAY_RGB,
                         "matching_map_pixels": water_pixels, "survey_pattern": pattern_pixels},
        "measurements": timings, "database_audit": audit,
        "images": {kind: {"path": path.name, "sha256": sha256(path)} for kind, path in
                   (("native", native_path), ("reference", reference_path), ("comparison", comparison_path))},
        "commands": {
            "import": list(map(str, acquisition)), "prepare": list(map(str, prepare)),
            "capture": list(map(str, [*viewer_command, "--portrayal", "native", "--size", f"{SIZE[0]}x{SIZE[1]}",
                                     "--snapshot", native_path, *view])),
            "reference": list(map(str, reference_command)),
        },
    }


def write_reports(output, manifest, failures):
    gallery = output / "openseamap"
    (gallery / "manifest.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
                                          encoding="utf-8")
    lines = ["# OpenSeaMap matched-view comparisons", "",
             "The left panels use the BBN native Vulkan renderer. The right panels use JOSM's standard OSM style "
             "and OpenSeaMap's INT-1 style on the same original vector snapshot. Each pair shares the same "
             "north-up EPSG:3857 view and 1200 × 800 map pixels.", "",
             "BBN uses the darker blue S-101 `PRTSUR01` incompletely surveyed pattern over light blue water with "
             "unknown depths. It traces waterway banks from source polygons and retains "
             "selected shoreline streets and buildings as geometry. Street names and general-purpose points of "
             "interest are filtered during import. The reference "
             "keeps the original road context. © OpenStreetMap contributors, ODbL 1.0. "
             "[OpenStreetMap copyright](https://www.openstreetmap.org/copyright)", ""]
    details = "[Source and camera manifest](manifest.json)"
    if manifest["ci_run_url"]:
        details += f" · [CI run]({manifest['ci_run_url']})"
    lines.extend([details, ""])
    for case in manifest["comparisons"]:
        images = case["images"]
        lines.extend([f"## {case['title']}", "", f"![Matched comparison]({images['comparison']['path']})", "",
                      f"[Native panel]({images['native']['path']}) · [Reference panel]({images['reference']['path']})",
                      "", f"Searchable names in BBN include {', '.join(case['accepted_names'])}. "
                      f"Excluded source names include {', '.join(case['excluded_names'])}.", ""])
        lines.extend([f"Indexed water-body names include {', '.join(case['water_body_names'])}.", ""])
        context = case["database_audit"]["shoreline_context"]
        if context["retained_geometry_only"]:
            context_note = "The SQLite audit confirms a shoreline street and building footprint without map labels or descriptive tags."
            if context["discarded_distant_objects"]:
                context_note += " The distant controls were excluded."
            lines.extend([context_note, ""])
    if failures:
        lines.extend(["## Failed captures", "", *[f"- {failure}" for failure in failures], ""])
    (gallery / "README.md").write_text("\n".join(lines), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cache-dir", type=Path, required=True)
    parser.add_argument("--catalogue", type=Path, help="Existing IHO S-101 portrayal ZIP")
    parser.add_argument("--revision", default=os.environ.get("GITHUB_SHA", "Unspecified"))
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        parser.error("use an empty output directory")
    for subdirectory in ("logs", "openseamap", "sources"):
        (output / subdirectory).mkdir()
    log_dir = output / "logs"
    cache = args.cache_dir.resolve()
    viewer = args.viewer.resolve(strict=True)
    if args.catalogue:
        catalogue = args.catalogue.resolve(strict=True)
    else:
        run([viewer, "--cache-dir", cache, "--prepare-catalogue"], log_dir / "prepare-catalogue.log")
        archives = list((cache / "portrayal").glob("Signed101_PC_*.zip"))
        if len(archives) != 1:
            raise RuntimeError("Expected a single verified IHO portrayal ZIP after --prepare-catalogue")
        catalogue = archives[0]
    fixture_metadata = json.loads((FIXTURES / "sources.json").read_text(encoding="utf-8"))
    shutil.copyfile(FIXTURES / "sources.json", output / "sources" / "sources.json")
    java, styles, reference = renderer(cache / "reference-renderer", log_dir)
    # Match the policy identifier used by the C++ ingestion fingerprint.
    decoder_header = (TOOLS.parent / "src" / "enc" / "openseamap.hpp").read_text(encoding="utf-8")
    policy = re.search(r'openSeaMapFilterVersion\s*=\s*"([^"]+)"', decoder_header).group(1)
    run_id = os.environ.get("GITHUB_RUN_ID")
    server = os.environ.get("GITHUB_SERVER_URL", "https://github.com")
    repository = os.environ.get("GITHUB_REPOSITORY", "bareboat-necessities/bbn-chartplotter")
    manifest = {
        "revision": args.revision, "plotter_sha256": sha256(viewer), "portrayal_catalogue_sha256": sha256(catalogue),
        "ci_run_url": f"{server}/{repository}/actions/runs/{run_id}" if run_id else None,
        "capture_backend": "BBN Chartplotter native Vulkan framebuffer", "reference_renderer": reference,
        "unknown_depth_survey_pattern": survey_pattern_catalogue(catalogue),
        "ingestion_filter_version": policy, "comparisons": [],
        **{key: value for key, value in fixture_metadata.items() if key != "cases"},
    }
    failures = []
    for case in fixture_metadata["cases"]:
        print(f"Capturing {case['title']}", flush=True)
        try:
            manifest["comparisons"].append(compare_case(case, viewer, output, cache, catalogue, java, styles, policy))
        except Exception as failure:
            summary = str(failure).partition("\n")[0] or type(failure).__name__
            failures.append(f"{case['id']}: {summary}")
            print(f"{case['id']}: {failure}", flush=True)
    write_reports(output, manifest, failures)
    if failures:
        raise SystemExit(f"OpenSeaMap comparison failed for {len(failures)} case(s). See the captured diagnostics.")


if __name__ == "__main__":
    main()
