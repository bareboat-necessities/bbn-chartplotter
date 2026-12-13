#!/usr/bin/env python3
"""Audit nested, settled terrain grids against a Vulkan upload trace."""

import argparse
import ctypes
import ctypes.util
import json
import math
from pathlib import Path
import sqlite3

import numpy as np


INTERVALS = 32
SIDE = INTERVALS + 3
WORLD_WIDTH = 40_075_016.68557849
COLUMN, ROW = np.meshgrid(np.arange(INTERVALS + 1), np.arange(INTERVALS + 1))
QUADRANT_EDGES = (COLUMN % 16 == 0) | (ROW % 16 == 0)


def decoder():
    library = ctypes.CDLL(ctypes.util.find_library("zstd"))
    library.ZSTD_getFrameContentSize.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    library.ZSTD_getFrameContentSize.restype = ctypes.c_uint64
    library.ZSTD_decompress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]
    library.ZSTD_decompress.restype = ctypes.c_size_t

    def decode(payload):
        size = library.ZSTD_getFrameContentSize(payload, len(payload))
        sample_bytes = 3 * SIDE * SIDE
        if not 3 + sample_bytes <= size < 32_000:
            raise ValueError("Unsupported normalized terrain sample payload")
        raw = ctypes.create_string_buffer(size)
        if library.ZSTD_decompress(raw, size, payload, len(payload)) != size:
            raise ValueError("Unable to decompress normalized terrain samples")
        records = np.frombuffer(raw, dtype=np.uint8, count=sample_bytes, offset=3).reshape(SIDE, SIDE, 3)
        heights = records[:, :, :2].copy().view("<i2").reshape(SIDE, SIDE).astype(float)
        return heights, records[:, :, 2]

    return decode


def interpolate(samples, stride):
    """Interpolate an aligned grid with the renderer's northeast–southwest diagonal."""
    x = np.minimum(COLUMN // stride * stride, INTERVALS - stride)
    y = np.minimum(ROW // stride * stride, INTERVALS - stride)
    fx = (COLUMN - x) / stride
    fy = (ROW - y) / stride
    nw, ne = samples[y, x], samples[y, x + stride]
    sw, se = samples[y + stride, x], samples[y + stride, x + stride]
    return np.where(fx + fy <= 1, nw * (1 - fx - fy) + ne * fx + sw * fy,
                    se * (fx + fy - 1) + ne * (1 - fy) + sw * (1 - fx))


def displaced_samples(heights, zoom, tile_y, land, args):
    ground_resolution = args.metres_per_pixel * math.cos(math.radians(args.latitude))
    scale = ground_resolution / (180 if land else 1100)
    gain = math.hypot(1, scale * (scale / (1 + scale))) ** 0.8 - 1
    exaggeration = np.float32((2 if land else 12) * (1 + 199 * math.tanh(gain / 199)))
    span = args.height * args.metres_per_pixel / max(0.5, math.cos(args.tilt))
    broad = np.clip((span - 3_000_000) / 15_000_000, 0, 1)
    latitude_weight = 1 - 0.92 * broad * broad * (3 - 2 * broad)
    knot_y = tile_y * INTERVALS + np.arange(-1, INTERVALS + 2)
    northing = math.pi * (1 - 2 * knot_y / (2 ** zoom * INTERVALS))
    latitude_scale = 1 + latitude_weight * (np.cosh(np.clip(northing, -math.pi, math.pi)) - 1)
    projected = exaggeration * heights * latitude_scale[:, None]
    if args.tilt == 0:
        return projected
    half_limit = max(1, 0.35 * args.height * args.metres_per_pixel / math.sin(args.tilt)) / 2
    excess = np.maximum(0, np.abs(projected) - half_limit)
    limited = np.minimum(np.abs(projected), half_limit) - half_limit * np.expm1(-excess / half_limit)
    return np.copysign(limited, projected)


def certify_density(heights, classes, zoom, tile_y, args):
    surface = classes[1, 1]
    if surface not in (1, 2) or (classes != surface).any() or (heights == -32_768).any():
        return INTERVALS, INTERVALS

    land = surface == 1
    magnitude = heights.min() if land else -heights.max()
    if magnitude < (0 if land else 5):
        return INTERVALS, INTERVALS

    if land:
        albedo_derivative = 0.42 / 5000 if magnitude < 5000 else 0
    else:
        albedo_derivative = 0.22 / (2 * math.sqrt(80 * magnitude)) if magnitude < 80 else 0

    displaced = displaced_samples(heights, zoom, tile_y, land, args)
    spacing = WORLD_WIDTH / (2 ** zoom * INTERVALS)
    dx = (displaced[1:-1, 2:] - displaced[1:-1, :-2]) / (2 * spacing)
    dy = (displaced[2:, 1:-1] - displaced[:-2, 1:-1]) / (2 * spacing)
    core = displaced[1:-1, 1:-1]
    elevations = heights[1:-1, 1:-1]
    pixel_scale = max(0.3, math.sin(args.tilt)) / args.metres_per_pixel
    optimistic = exact_edges = INTERVALS
    for stride in (4, 2):
        displacement = np.abs(core - interpolate(core, stride))
        gradient = np.hypot(dx - interpolate(dx, stride), dy - interpolate(dy, stride))
        residual = np.abs(elevations - interpolate(elevations, stride))
        if (displacement.max() * pixel_scale > args.error_pixels * 0.75 or gradient.max() > 0.008 * 0.75
                or residual.max() * albedo_derivative > 0.002 * 0.75):
            continue
        optimistic = min(optimistic, INTERVALS // stride)
        if all(error[QUADRANT_EDGES].max() <= 1e-8 for error in (displacement, gradient, residual)):
            exact_edges = min(exact_edges, INTERVALS // stride)
    return optimistic, exact_edges


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("database", type=Path, help="Normalized terrain SQLite file")
    parser.add_argument("trace", type=Path, help="Terrain trace from the same camera and source inventory")
    parser.add_argument("--latitude", type=float, required=True)
    parser.add_argument("--metres-per-pixel", type=float, required=True)
    parser.add_argument("--tilt", type=float, default=65)
    parser.add_argument("--height", type=int, default=400)
    parser.add_argument("--error-pixels", type=float, default=0.25)
    args = parser.parse_args()
    if (not -85.06 <= args.latitude <= 85.06 or not 0 <= args.tilt < 90
            or not math.isfinite(args.metres_per_pixel) or not math.isfinite(args.error_pixels)
            or min(args.height, args.metres_per_pixel, args.error_pixels) <= 0):
        parser.error("Invalid camera scale, latitude, tilt, height or error budget")
    args.tilt = math.radians(args.tilt)

    events = json.loads(args.trace.read_text())["traceEvents"]
    uploaded = {tuple(event["args"].get(axis, 0) for axis in ("zoom", "x", "y")) for event in events
                if event["name"] == "gpu_upload_submission"}
    decode = decoder()
    approximate = {str(density): 0 for density in (8, 16, 32)}
    exact_edges = approximate.copy()
    with sqlite3.connect(args.database.resolve(strict=True).as_uri() + "?mode=ro", uri=True) as db:
        for zoom, x, y in sorted(uploaded):
            row = db.execute(
                "SELECT samples FROM terrain_tiles WHERE zoom=? AND x=? AND y=? ORDER BY id DESC LIMIT 1",
                (zoom, x, y),
            ).fetchone()
            if not row:
                continue
            density, edge_density = certify_density(*decode(row[0]), zoom, y, args)
            approximate[str(density)] += 1
            exact_edges[str(edge_density)] += 1

    print(json.dumps({
        "uploaded_tiles": len(uploaded),
        "audited_tiles": sum(approximate.values()),
        "interior_error_only": approximate,
        "exact_shared_edges": exact_edges,
    }, indent=2))


if __name__ == "__main__":
    main()
