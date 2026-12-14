#!/usr/bin/env python3
"""Compare LOD selection models against the same 257 x 257 elevation crop."""

import argparse
from dataclasses import dataclass
import heapq
from math import hypot, isfinite, sin, sqrt, radians
from pathlib import Path
from time import perf_counter


INTERVALS = 32
SIDE = 257
CENTER = (97, 173)


@dataclass(frozen=True)
class Patch:
    x: int
    y: int
    size: int

    def children(self):
        half = self.size // 2
        return (Patch(self.x + dx, self.y + dy, half) for dy in (0, half) for dx in (0, half))

    def distance(self, metric):
        dx = max(self.x - CENTER[0], CENTER[0] - self.x - self.size, 0)
        dy = max(self.y - CENTER[1], CENTER[1] - self.y - self.size, 0)
        return metric(dx, dy)


def crop(path):
    with path.open(encoding="utf-8") as source:
        values = tuple(float(row.split()[2]) for row in source)
    if len(values) != SIDE * SIDE or any(not isfinite(z) or not -12000 <= z <= 9000 for z in values):
        raise ValueError(f"{path} must be a complete {SIDE} x {SIDE} GDAL XYZ crop in metres")
    return values


def edge_error(heights, origin, step, size, stride):
    """Maximum error between knots along a horizontal or vertical patch edge."""
    maximum = 0.0
    for offset in range(origin, origin + size * step, stride * step):
        start = heights[offset]
        end = heights[offset + stride * step]
        for i in range(1, stride):
            estimate = start + (end - start) * (i / stride)
            maximum = max(maximum, abs(heights[offset + i * step] - estimate))
    return maximum


def error(patch, heights, span):
    """Maximum error on the closed patch and squared error on its owned samples."""
    stride = patch.size // INTERVALS
    if stride == 1:
        return 0.0, 0.0
    right = patch.x + patch.size
    bottom = patch.y + patch.size
    maximum = squared = 0.0
    for y in range(patch.y, bottom, stride):
        for x in range(patch.x, right, stride):
            start = y * SIDE + x
            a, b = heights[start], heights[start + stride]
            c = heights[start + SIDE * stride]
            d = heights[start + (SIDE + 1) * stride]
            # Shared endpoints belong to the next cell. Include the terminal
            # crop edges, where there is no next cell, exactly once.
            for j in range(stride + (y + stride == SIDE - 1)):
                for i in range(stride + (x + stride == SIDE - 1)):
                    u, v = i / stride, j / stride
                    estimate = (a + (b - a) * u + (c - a) * v if i + j <= stride else
                                d + (c - d) * (1 - u) + (b - d) * (1 - v))
                    delta = abs(heights[start + j * SIDE + i] - estimate) * span
                    maximum = max(maximum, delta)
                    squared += delta * delta
    # Adjacent patches own the interior right and bottom edges for RMS, but
    # each patch's peak contributes to its own refinement decision.
    if right < SIDE - 1:
        maximum = max(maximum, edge_error(heights, patch.y * SIDE + right, SIDE, patch.size, stride) * span)
    if bottom < SIDE - 1:
        maximum = max(maximum, edge_error(heights, bottom * SIDE + patch.x, 1, patch.size, stride) * span)
    return maximum, squared


def select(split, patch=Patch(0, 0, SIDE - 1)):
    if patch.size == INTERVALS or not split(patch):
        return [patch]
    return [leaf for child in patch.children() for leaf in select(split, child)]


def compare(heights, metres_per_pixel, target, triangle_budget):
    # This projects the vertical component of an orthographic chart camera.
    # Deliberately omit the production shader's clipping and source transitions.
    heights = tuple(z * (2 if z >= 0 else 12) for z in heights)
    span = sin(radians(65)) / metres_per_pixel
    approximations = {}
    root = Patch(0, 0, SIDE - 1)

    def build(patch):
        approximations[patch] = error(patch, heights, span)
        if patch.size > INTERVALS:
            for child in patch.children():
                build(child)

    def priority(patch):
        return approximations[patch][0] / (1 + 4 * patch.distance(hypot) / SIDE)

    def budgeted():
        def entry(patch):
            return -priority(patch), patch.x, patch.y, patch

        leaves = [entry(root)]
        while 2 * INTERVALS ** 2 * (len(leaves) + 3) <= triangle_budget:
            highest, _, _, patch = leaves[0]
            if -highest <= target:
                break
            heapq.heappop(leaves)
            for child in patch.children():
                heapq.heappush(leaves, entry(child))
        return [patch for _, _, _, patch in leaves]

    methods = {
        "uniform": lambda: select(lambda _: True),
        "square-distance-bands": lambda: select(lambda patch: patch.distance(max) < 0.88 * patch.size),
        "radial-distance-bands": lambda: select(lambda patch: patch.distance(hypot) < 0.88 * patch.size),
        "projected-error": lambda: select(lambda patch: priority(patch) > target),
        "strict-projected-error": lambda: select(lambda patch: approximations[patch][0] > target),
        "budgeted-projected-error": budgeted,
    }
    begin = perf_counter()
    build(root)
    index_ms = (perf_counter() - begin) * 1000
    for name, selection in methods.items():
        begin = perf_counter()
        leaves = selection()
        elapsed = (perf_counter() - begin) * 1e6
        errors = tuple(approximations[leaf] for leaf in leaves)
        triangles = len(leaves) * INTERVALS * INTERVALS * 2
        # ReliefVertex plus the baseline's tile-local uint32 index stream.
        mesh_bytes = len(leaves) * ((INTERVALS + 1) ** 2 * 32 + INTERVALS ** 2 * 6 * 4)
        # Candidate uses RGBA8 with signed height in two channels and a material byte.
        height_bytes = len(leaves) * (INTERVALS + 3) ** 2 * 4
        rms = sqrt(sum(squared for _, squared in errors) / SIDE ** 2)
        yield (name, len(leaves), triangles, mesh_bytes, height_bytes,
               max(maximum for maximum, _ in errors), rms, index_ms, elapsed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xyz", type=Path, nargs="+", help="257 x 257 GDAL XYZ raster crops")
    parser.add_argument("--metres-per-pixel", type=float, default=1000)
    parser.add_argument("--target-pixels", type=float, default=2)
    parser.add_argument("--triangle-budget", type=int, default=65_536)
    args = parser.parse_args()
    if any(not isfinite(value) or value <= 0 for value in (args.metres_per_pixel, args.target_pixels)):
        parser.error("choose finite positive scale and error")
    if args.triangle_budget < 2 * INTERVALS ** 2:
        parser.error("the triangle budget must fit one patch")
    print("crop,method,patches,triangles,expanded_mesh_bytes,height_texture_bytes,max_px,rms_px,error_index_ms,selection_us")
    for path in args.xyz:
        for name, count, tris, mesh, texture, peak, rms, index_ms, elapsed in compare(
                crop(path), args.metres_per_pixel, args.target_pixels, args.triangle_budget):
            print(f"{path.stem},{name},{count},{tris},{mesh},{texture},{peak:.3f},{rms:.3f},{index_ms:.3f},{elapsed:.3f}")


if __name__ == "__main__":
    main()
