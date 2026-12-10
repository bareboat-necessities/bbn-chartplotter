#!/usr/bin/env python3
"""Capture native Inland ENC frames and matched USACE and WSV map references."""

import argparse
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import urllib.parse

from PIL import ImageChops

from compare_native_portrayal import (
    Area, SIZE, capture, compose, coordinate_list, download, read_png, run, sha256, snapshot_bounds,
)

USACE_EXPORT = (
    "https://ienccloud.us/arcgis/rest/services/IENC/USACE_IENC_Master_Service/MapServer/export"
)
WSV_WMS = "https://via.bund.de/wsv/ienc/wms"
NATIVE_PROFILE = ("--palette", "day", "--symbols", "traditional", "--no-relief", "--prefetch-nm", "0")
AREAS = {
    "usace": (
        Area("allegheny-harmar", "Allegheny River near Harmar", -79.8417, 40.5335, 3.5),
        Area("monongahela-braddock", "Monongahela River at Braddock", -79.865, 40.392, 3),
    ),
    "elwis": (
        Area("lahn-lahnstein", "Lahn River at Lahnstein", 7.625, 50.309, 5),
        Area("peene-anklam", "Peene River at Anklam", 13.682, 53.857, 7),
    ),
}


def usace_reference(bbox, target, logs):
    url = USACE_EXPORT + "?" + urllib.parse.urlencode({
        "bbox": coordinate_list(bbox), "bboxSR": "3857", "imageSR": "3857",
        "size": f"{SIZE[0]},{SIZE[1]}", "format": "png32", "dpi": "96", "transparent": "false", "f": "json",
    })
    metadata_path = target.with_suffix(".json")
    download(url, metadata_path, logs / f"{target.stem}-export.log")
    metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    extent = metadata["extent"]
    actual = [extent[key] for key in ("xmin", "ymin", "xmax", "ymax")]
    crs = extent["spatialReference"]
    if crs.get("latestWkid", crs.get("wkid")) != 3857 or (metadata["width"], metadata["height"]) != SIZE:
        raise RuntimeError(f"USACE returned an unexpected CRS or image size for {target.name}")
    if any(not math.isclose(a, b, rel_tol=0, abs_tol=1e-4) for a, b in zip(actual, bbox)):
        raise RuntimeError(f"USACE adjusted the requested bounds for {target.name} to {actual}")
    image_url = urllib.parse.urlsplit(metadata["href"])
    if image_url.scheme != "https" or image_url.netloc != "ienccloud.us":
        raise RuntimeError(f"USACE returned an unexpected image host for {target.name}")
    download(metadata["href"], target, logs / f"{target.stem}.log")
    return {
        "url": url, "title": "USACE IENCCloud GIS map",
        "source": "https://doi.org/10.21949/1528017",
        "credit": "USACE, US Army Geospatial Center, US Coast Guard, IIC Technologies",
        "bbox_epsg_3857": actual,
    }


def wsv_reference(bbox, target, logs):
    url = WSV_WMS + "?" + urllib.parse.urlencode({
        "SERVICE": "WMS", "VERSION": "1.3.0", "REQUEST": "GetMap", "LAYERS": "IENC", "STYLES": "",
        "CRS": "EPSG:3857", "BBOX": coordinate_list(bbox), "WIDTH": SIZE[0], "HEIGHT": SIZE[1],
        "FORMAT": "image/png", "TRANSPARENT": "FALSE",
    })
    download(url, target, logs / f"{target.stem}.log")
    return {
        "url": url, "title": "WSV Inland ENC WMS",
        "source": WSV_WMS + "?service=WMS&request=GetCapabilities",
        "credit": "Wasserstraßen- und Schifffahrtsverwaltung des Bundes (WSV)",
        "license": "https://www.govdata.de/dl-de/zero-2-0",
        "bbox_epsg_3857": bbox,
    }


def installed_cells(query, provider, cache, logs):
    text = run([query, cache / "chart-inventory.sqlite", "inventory", "installed"], logs)
    cells = []
    for line in text.splitlines()[1:]:  # The shared runner records the command on the first line.
        record = json.loads(line)
        if not record["identity"].startswith(provider + ":") or not any(
            item["dimension"] == "activation" and item["state"] == "active" for item in record["observations"]
        ):
            continue
        package = Path(record["source"])
        cells.append({
            "id": record["cell"], "producer": record["producer"], "edition": record["edition"],
            "update": record["update"], "compilation_scale": record["compilationScale"],
            "package": package.name, "package_version": record["providerFingerprint"],
            "package_sha256": sha256(package),
        })
    if not cells:
        raise RuntimeError(f"No active {provider} cell was recorded in {cache}")
    return sorted(cells, key=lambda cell: cell["id"])


def compare_area(area, provider, viewer, query, catalogue, cache, output):
    print(f"Capturing {area.title}", flush=True)
    directory = output / provider
    directory.mkdir(exist_ok=True)
    logs = output / "logs"
    native_path = directory / f"{area.name}-native.png"
    reference_path = directory / f"{area.name}-reference.png"
    comparison_path = directory / f"{area.name}-comparison.png"
    expected, lonlat = area.viewport()
    coordinates = coordinate_list(lonlat)
    area_cache = cache / "inland" / area.name
    native, log = capture([viewer, "--cache-dir", area_cache, "--catalogue", catalogue],
                          native_path, logs / f"{area.name}-vulkan.log", None,
                          ["--chart-provider", provider, "--area", coordinates, "--view", coordinates, *NATIVE_PROFILE])
    bbox = snapshot_bounds(log, expected)
    cells = installed_cells(query, provider, area_cache, logs / f"{area.name}-inventory.log")
    fetch_reference = usace_reference if provider == "usace" else wsv_reference
    source = fetch_reference(bbox, reference_path, logs)
    reference = read_png(reference_path)
    if ImageChops.difference(native, reference).getbbox() is None:
        raise RuntimeError(f"{area.title} native and publisher images are identical")
    compose(area, native, reference, bbox, source["url"], comparison_path, source["title"])
    return {
        "id": area.name, "title": area.title, "provider": provider, "crs": "EPSG:3857", "image_size": SIZE,
        "view_lonlat": lonlat, "bbox_epsg_3857": bbox, "projected_metres_per_pixel": area.projected_metres_per_pixel,
        "cells": cells, "retrieved_utc": datetime.now(timezone.utc).isoformat(),
        "native": {"path": str(native_path.relative_to(output)), "sha256": sha256(native_path)},
        "reference": {**source, "path": str(reference_path.relative_to(output)), "sha256": sha256(reference_path)},
        "comparison": str(comparison_path.relative_to(output)),
        "comparison_sha256": sha256(comparison_path),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cache-dir", type=Path, required=True)
    parser.add_argument("--catalogue", type=Path, required=True, help="Pinned S-101 portrayal ZIP")
    parser.add_argument("--revision", default=os.environ.get("GITHUB_SHA", "Unspecified"))
    args = parser.parse_args()

    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        parser.error("use an empty output directory")
    (output / "logs").mkdir()
    viewer = args.viewer.resolve(strict=True)
    query = viewer.with_name("chart-query").resolve(strict=True)
    cache = args.cache_dir.resolve()
    catalogue = args.catalogue.resolve(strict=True)
    comparisons = [
        compare_area(area, provider, viewer, query, catalogue, cache, output)
        for provider, areas in AREAS.items() for area in areas
    ]
    manifest = {
        "revision": args.revision, "plotter_sha256": sha256(viewer),
        "capture_backend": "BBN Chartplotter native Vulkan framebuffer",
        "native_profile": NATIVE_PROFILE, "inland_comparisons": comparisons,
    }
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
