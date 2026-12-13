#!/usr/bin/env python3
"""Test omission of isolated elevation samples certified by one local plane."""

import argparse
import csv
from pathlib import Path
from statistics import median
import sys
from time import perf_counter

import numpy as np


def read_grid(path):
    points = np.loadtxt(path, ndmin=2)
    if points.shape[1] != 3 or not np.isfinite(points).all():
        raise ValueError(f"{path} must be a complete XYZ file")
    rows = np.flatnonzero(np.r_[True, np.diff(points[:, 1]) != 0, True])
    if len(rows) < 4 or np.any(np.diff(rows) != rows[1]):
        raise ValueError(f"{path} does not have a regular raster grid")
    width = rows[1]
    values = points[:, 2].reshape(-1, width)
    if width < 3 or np.any(values != np.trunc(values)) or np.any(np.abs(values) > 32767):
        raise ValueError(f"{path} must contain signed metre elevations without NoData")
    return values.astype(np.int32)


def omit(grid, height_error, slope_error, horizontal):
    height, width = grid.shape
    rows, columns = slice(1, height - 1, 2), slice(1, width - 1, 2)
    samples = {(x, y): grid[1 + y:height - 1 + y:2, 1 + x:width - 1 + x:2]
               for y in (-1, 0, 1) for x in (-1, 0, 1)}
    centre = grid[rows, columns]
    # The eight untouched neighbors determine the plane independently of the
    # point being tested. Denominator 24 keeps all coefficients exact.
    total = sum(samples[key] for key in samples if key != (0, 0))
    intercept = 3 * total
    east = 0 if horizontal else 4 * sum(samples[1, y] - samples[-1, y] for y in (-1, 0, 1))
    south = 0 if horizontal else 4 * sum(samples[x, 1] - samples[x, -1] for x in (-1, 0, 1))
    predicted = np.sign(total) * ((np.abs(total) + 4) // 8)
    land = centre > 0
    keep_plane = np.abs(predicted - centre) <= min(height_error, slope_error)
    for (x, y), samples_at in samples.items():
        keep_plane &= (samples_at > 0) == land
        keep_plane &= np.abs(24 * samples_at - (intercept + east * x + south * y)) <= 24 * height_error
        if x < 1:
            keep_plane &= np.abs(24 * (samples[x + 1, y] - samples_at) - east) <= 24 * slope_error
        if y < 1:
            keep_plane &= np.abs(24 * (samples[x, y + 1] - samples_at) - south) <= 24 * slope_error
        if abs(x) + abs(y) == 1:
            keep_plane &= np.abs(24 * (samples_at - predicted) - (east * x + south * y)) <= 24 * slope_error
    keep_plane &= (predicted > 0) == land
    return keep_plane, predicted


def summarize(grid, height_error, slope_error, horizontal):
    times = []
    for _ in range(11):
        start = perf_counter()
        omitted, predicted = omit(grid, height_error, slope_error, horizontal)
        times.append((perf_counter() - start) * 1000)
    height, width = grid.shape
    decoded = grid.copy()
    interior = decoded[1:height - 1:2, 1:width - 1:2]
    interior[omitted] = predicted[omitted]
    delta = decoded - grid
    boundary = max(np.abs(delta[[0, -1], :]).max(), np.abs(delta[:, [0, -1]]).max())
    signs = np.count_nonzero((decoded > 0) != (grid > 0))
    maximum = np.abs(delta).max()
    slope_change = max(np.abs(np.diff(delta, axis=0)).max(), np.abs(np.diff(delta, axis=1)).max())
    if boundary or signs or maximum > height_error or slope_change > slope_error:
        raise AssertionError("A reconstructed sample exceeded its plane, boundary, or slope limits")
    count = int(omitted.sum())
    packed = min(2 * grid.size, (omitted.size + 7) // 8 + 2 * (grid.size - count))
    return (int(grid.size), count, int(packed), int(maximum), int(slope_change), round(median(times[1:]), 3))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("grids", type=Path, nargs="+")
    args = parser.parse_args()
    output = csv.writer(sys.stdout)
    output.writerow(("grid", "fit", "height_limit_m", "slope_limit_m_per_sample", "samples", "omitted",
                     "packed_bytes", "max_error_m", "max_slope_change_m_per_sample", "bake_ms"))
    y, x = np.indices((257, 257))
    inputs = [("synthetic-tilted", 2 * x - y - 2000), ("synthetic-shelf", np.where(x < 128, -2000, -3000))]
    inputs.extend((path.stem, read_grid(path)) for path in args.grids)
    for label, grid in inputs:
        for horizontal in (False, True):
            for tolerance in (0, 1, 2):
                output.writerow((label, "horizontal" if horizontal else "affine", tolerance, tolerance,
                                 *summarize(grid, tolerance, tolerance, horizontal)))


if __name__ == "__main__":
    main()
