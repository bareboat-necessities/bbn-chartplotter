#!/usr/bin/env python3
"""Capture private matched views of Brazil and Peru's official raster charts."""

import argparse
from dataclasses import dataclass
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
from urllib.parse import urlencode

from compare_inland_portrayal import installed_cells
from compare_native_portrayal import (
    Area, SIZE, capture, compose, coordinate_list, download, read_png, run, sha256, snapshot_bounds,
)

BRAZIL_WMS = "https://idem.marinha.mil.br/geoserver/carta_nautica/wms"
PERU_ARCHIVES = "https://www.dhn.mil.pe/Archivos/cartografia/cartas_raster/cartas"
TERMS = {
    "brasil": "https://www.marinha.mil.br/chm/dados-do-segnav/cartas-raster",
    "peru": "https://www.dhn.mil.pe/portal/cartas-raster",
}
PROFILE = ("--no-relief", "--prefetch-nm", "0")


@dataclass(frozen=True)
class RasterCase:
    provider: str
    number: str
    area: Area
    kap_member: str = ""


CASES = (
    RasterCase("brasil", "1501", Area("guanabara-bay", "Baía de Guanabara", -43.159, -22.907, 9)),
    RasterCase("brasil", "1712", Area("santos-north", "Porto de Santos (parte norte)", -46.325, -23.932, 5)),
    RasterCase("peru", "2235", Area("callao-harbor", "Puerto del Callao", -77.148, -12.052, 4),
               "BSB_2235/PE_223501.KAP"),
    RasterCase("peru", "2231", Area("ancon-bay", "Bahía Ancón", -77.184, -11.772, 4),
               "BSB_2231/223101.KAP"),
)


def brazil_reference(case, bounds, target, logs):
    layer = "carta_" + case.number
    url = BRAZIL_WMS + "?" + urlencode({
        "SERVICE": "WMS", "VERSION": "1.3.0", "REQUEST": "GetMap",
        "LAYERS": layer, "STYLES": "", "CRS": "EPSG:3857", "BBOX": coordinate_list(bounds),
        "WIDTH": SIZE[0], "HEIGHT": SIZE[1], "FORMAT": "image/png", "TRANSPARENT": "FALSE",
    })
    download(url, target, logs / f"{target.stem}.log")
    return {
        "url": url, "title": f"DHN/CHM official WMS · chart {case.number}",
        "producer": "Diretoria de Hidrografia e Navegação / Centro de Hidrografia da Marinha",
        "layer": layer, "edition": None,
    }


def peru_reference(case, bounds, target, logs):
    url = f"{PERU_ARCHIVES}/BSB_{case.number}.rar"
    with TemporaryDirectory(prefix="chart_api-raster-reference-") as work:
        directory = Path(work)
        archive = directory / "chart.rar"
        source = directory / case.kap_member
        download(url, archive, logs / f"{target.stem}-archive.log")
        run(["bsdtar", "-xf", archive, "-C", directory, case.kap_member], logs / f"{target.stem}-unpack.log")
        if not source.is_file() or not source.resolve().is_relative_to(directory):
            raise RuntimeError(f"Expected official sheet {case.kap_member}")
        raster = directory / "source.vrt"
        warped = directory / "reference.tif"
        run(["gdal_translate", "-of", "VRT", "-expand", "rgb", source, raster],
            logs / f"{target.stem}-expand.log")
        run(["gdalwarp", "-t_srs", "EPSG:3857", "-te", *bounds, "-ts", *SIZE,
             "-r", "near", "-dstalpha", raster, warped], logs / f"{target.stem}-warp.log")
        text = run(["gdalinfo", "-json", warped], logs / f"{target.stem}-extent.log")
        grid = json.loads(text.split("\n", 1)[1])
        x, dx, row_x, y, column_y, dy = grid["geoTransform"]
        actual = (x, y + SIZE[1] * dy, x + SIZE[0] * dx, y)
        if (tuple(grid["size"]) != SIZE or row_x or column_y or
                any(not math.isclose(a, b, rel_tol=0, abs_tol=1e-4) for a, b in zip(actual, bounds))):
            raise RuntimeError(f"Expected {bounds}, got {actual} in the independent GDAL render")
        run(["gdal_translate", "--config", "GDAL_PAM_ENABLED", "NO", "-of", "PNG", warped, target],
            logs / f"{target.stem}.log")
        return {
            "url": url, "title": f"DIHIDRONAV chart {case.number} · GDAL reference",
            "producer": "Dirección de Hidrografía y Navegación de la Marina de Guerra del Perú",
            "archive_sha256": sha256(archive), "kap_member": case.kap_member, "kap_sha256": sha256(source),
        }


def compare(case, viewer, query, cache, output, profile, native_title):
    area = case.area
    print(f"Capturing {area.title}", flush=True)
    directory = output / case.provider
    directory.mkdir(exist_ok=True)
    logs = output / "logs"
    native_file = directory / f"{area.name}-native.png"
    reference_file = directory / f"{area.name}-reference.png"
    comparison_file = directory / f"{area.name}-comparison.png"
    expected, lonlat = area.viewport()
    coordinates = coordinate_list(lonlat)
    area_cache = cache / "raster" / area.name
    native, log = capture(
        [viewer, "--cache-dir", area_cache], native_file, logs / f"{area.name}-vulkan.log", 1,
        ["--chart-provider", case.provider, "--chart-cell", f"{case.provider}:{case.number}",
         "--area", coordinates, "--view", coordinates, *profile],
        chart_label="raster chart",
    )
    bounds = snapshot_bounds(log, expected)
    cells = installed_cells(query, case.provider, area_cache, logs / f"{area.name}-inventory.log")
    if len(cells) != 1 or cells[0]["id"] != case.number:
        raise RuntimeError(f"Expected installed chart {case.provider}:{case.number}")
    chart = cells[0]
    reference = brazil_reference if case.provider == "brasil" else peru_reference
    source = reference(case, bounds, reference_file, logs)
    if case.provider == "peru" and source["archive_sha256"] != chart["package_sha256"]:
        raise RuntimeError(f"DIHIDRONAV served different archives for chart {case.number} during capture")
    compose(area, native, read_png(reference_file), bounds, source["url"], comparison_file, source["title"],
            native_title=native_title)
    return {
        "id": area.name, "title": area.title, "provider": case.provider, "chart": chart,
        "crs": "EPSG:3857", "bbox_epsg_3857": bounds, "view_lonlat": lonlat, "image_size": SIZE,
        "projected_metres_per_pixel": area.projected_metres_per_pixel, "terms": TERMS[case.provider],
        "retrieved_utc": datetime.now(timezone.utc).isoformat(),
        "native": {"path": str(native_file.relative_to(output)), "sha256": sha256(native_file)},
        "reference": {**source, "path": str(reference_file.relative_to(output)), "sha256": sha256(reference_file)},
        "comparison": str(comparison_file.relative_to(output)), "comparison_sha256": sha256(comparison_file),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cache-dir", type=Path, required=True)
    parser.add_argument("--provider", choices=TERMS, help="Capture only this provider")
    parser.add_argument("--offline", action="store_true",
                        help="Render native frames from cache. Publisher references are still fetched.")
    parser.add_argument("--native-label", default="BBN Chartplotter native Vulkan",
                        help="Label above the chartplotter frame")
    parser.add_argument("--native-source-note", help="Record the provenance of an operator-seeded chart cache")
    parser.add_argument("--revision", default=os.environ.get("GITHUB_SHA", "Unspecified"))
    args = parser.parse_args()

    if args.provider != "brasil":
        required = ("gdal_translate", "gdalwarp", "gdalinfo", "bsdtar")
        missing = [tool for tool in required if not shutil.which(tool)]
        if missing:
            parser.error("install gdal-bin and libarchive-tools to render Peru references (missing " +
                         ", ".join(missing) + ")")
    output = args.output.resolve()
    output.mkdir(mode=0o700, parents=True, exist_ok=True)
    if any(output.iterdir()):
        parser.error("use an empty private output directory")
    (output / "logs").mkdir()
    viewer = args.viewer.resolve(strict=True)
    query = viewer.with_name("chart-query").resolve(strict=True)
    profile = (*PROFILE, "--offline") if args.offline else PROFILE
    comparisons = [compare(case, viewer, query, args.cache_dir.resolve(), output, profile, args.native_label)
                   for case in CASES if args.provider is None or case.provider == args.provider]
    manifest = {
        "revision": args.revision, "plotter_sha256": sha256(viewer),
        "capture_backend": "BBN Chartplotter native Vulkan framebuffer",
        "native_profile": profile, "native_label": args.native_label, "raster_comparisons": comparisons,
    }
    if args.native_source_note:
        manifest["native_source_note"] = args.native_source_note
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
