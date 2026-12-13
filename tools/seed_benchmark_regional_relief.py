#!/usr/bin/env python3
"""Make a repeatable regional preparation seed from a real GEBCO elevation grid."""

import argparse
import math
from pathlib import Path

from osgeo import gdal

from render_world_relief import Case, latitude, longitude


ZOOM = 7
SIDE = 1 << ZOOM
PAD = 3 / 48
REGIONS = (
    ("abyssal Pacific", -145, -21),
    ("Mid-Atlantic Ridge", -45, 25),
    ("Mariana Trench", 143, 12),
    ("Peru and Chile", -74, -22),
    ("Hawaii", -155, 20),
    ("North Atlantic coast", -74, 41),
    ("Himalayas", 87, 30),
    ("Alps", 11, 47),
    ("Norway", 7, 62),
    ("Antimeridian", 179, -17),
)


def tile_workload(count):
    remaining = {(x, y) for x in range(SIDE) for y in range(SIDE)}
    ranked = []
    for name, lon, lat in REGIONS:
        cx, cy = Case(name, lon, lat, ZOOM).center()

        def rank(tile):
            x, y = tile
            dx = (x + 0.5 - cx + SIDE / 2) % SIDE - SIDE / 2
            return dx * dx + (y + 0.5 - cy) ** 2, y, x

        ranked.append((name, iter(sorted(remaining, key=rank))))
    for index in range(count):
        name, tiles = ranked[index % len(ranked)]
        tile = next(tile for tile in tiles if tile in remaining)
        remaining.remove(tile)
        yield name, tile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gebco", type=Path, help="worldwide GEBCO 2026 NetCDF elevation grid")
    parser.add_argument("seed", type=Path, help="new output directory for --cache-dir")
    parser.add_argument("--tiles", type=int, default=100, help="number of distinct regional targets")
    args = parser.parse_args()
    if not 1 <= args.tiles <= 10_000:
        parser.error("choose between 1 and 10,000 tiles")

    gdal.UseExceptions()
    dataset = gdal.Open(str(args.gebco))
    west, dx, x_rotation, north, y_rotation, dy = dataset.GetGeoTransform()
    reference = dataset.GetSpatialRef()
    if (dataset.GetDriver().ShortName != "netCDF" or dataset.RasterCount != 1
            or x_rotation != 0 or y_rotation != 0 or dx <= 0 or dy >= 0
            or reference is None or not reference.IsGeographic()
            or west > -179.9 or west + dx * dataset.RasterXSize < 179.9
            or north < 85.1 or north + dy * dataset.RasterYSize > -85.1):
        parser.error("the source must be a north-up single-band worldwide geographic elevation grid")

    args.seed.mkdir(parents=True, exist_ok=False)
    source_cache = args.seed / "relief-v1" / "gebco-2026" / str(ZOOM)
    totals = dict.fromkeys((name for name, _, _ in REGIONS), 0)
    for name, (x, y) in tile_workload(args.tiles):
        left = max(west, longitude(x - PAD, SIDE))
        right = min(west + dx * dataset.RasterXSize, longitude(x + 1 + PAD, SIDE))
        top = min(north, latitude(y - PAD, SIDE))
        bottom = max(north + dy * dataset.RasterYSize, latitude(y + 1 + PAD, SIDE))
        x0 = math.floor((left - west) / dx)
        x1 = min(dataset.RasterXSize, math.ceil((right - west) / dx))
        y0 = math.floor((top - north) / dy)
        y1 = min(dataset.RasterYSize, math.ceil((bottom - north) / dy))
        # Keep source samples and their geographic alignment. The cache accepts
        # regional windows up to 2048 pixels per dimension.
        width, height = x1 - x0, y1 - y0
        if min(width, height) < 1 or max(width, height) > 2048:
            raise ValueError(f"GEBCO window {width}x{height} is outside the regional cache range")
        target = source_cache / str(x) / f"{y}.nc"
        target.parent.mkdir(parents=True, exist_ok=True)
        cropped = gdal.Translate(str(target), dataset, format="netCDF", srcWin=(x0, y0, width, height),
                                 creationOptions=["FORMAT=NC"])
        cropped.Close()
        totals[name] += 1
    print(f"GEBCO 2026 regional preparation seed: {args.tiles:,} tiles at zoom {ZOOM}")
    for name, total in totals.items():
        if total:
            print(f"  {name}: {total:,}")


if __name__ == "__main__":
    main()
