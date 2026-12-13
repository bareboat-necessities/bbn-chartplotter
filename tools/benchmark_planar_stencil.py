#!/usr/bin/env python3
"""Test omission of isolated elevation samples certified by one local plane."""

import argparse
import csv
import ctypes
from ctypes.util import find_library
from pathlib import Path
from statistics import median
import sys
from time import perf_counter

import numpy as np


RING = tuple((x, y) for y in (-1, 0, 1) for x in (-1, 0, 1) if x or y)
CROSS = ((-1, 0), (1, 0), (0, -1), (0, 1))


def neighbor_mean(total, count):
    return np.sign(total) * ((np.abs(total) + count // 2) // count)


def checkerboard_points(shape):
    rows, columns = np.ogrid[:shape[0], :shape[1]]
    return (rows + columns) % 2 == 1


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


def omit(grid, height_error, slope_error, horizontal, checkerboard=False):
    height, width = grid.shape
    step = 1 if checkerboard else 2
    support = CROSS if checkerboard else RING
    samples = {(x, y): grid[1 + y:height - 1 + y:step, 1 + x:width - 1 + x:step]
               for y in (-1, 0, 1) for x in (-1, 0, 1)}
    centre = samples[0, 0]
    # The untouched neighbors fit the plane independently of the omitted point.
    # Denominator 24 represents both stencil fits exactly.
    total = sum(samples[key] for key in support)
    intercept = (24 // len(support)) * total
    east = south = 0
    if not horizontal:
        arms = (0,) if checkerboard else (-1, 0, 1)
        gradient = 12 // len(arms)
        east = gradient * sum(samples[1, y] - samples[-1, y] for y in arms)
        south = gradient * sum(samples[x, 1] - samples[x, -1] for x in arms)
    predicted = neighbor_mean(total, len(support))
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
    if checkerboard:
        keep_plane &= checkerboard_points(centre.shape)
    return keep_plane, predicted


def decode_stencil(payload, shape, checkerboard):
    height, width = shape
    step = 1 if checkerboard else 2
    support = CROSS if checkerboard else RING
    interior = np.s_[1:-1:step, 1:-1:step]
    omitted = np.zeros(shape, dtype=np.bool_)
    points = omitted[interior]
    eligible = checkerboard_points(points.shape) if checkerboard else np.ones_like(points)
    count = np.count_nonzero(eligible)
    offset = 1 + (count + 7) // 8
    points[eligible] = np.unpackbits(np.frombuffer(payload[1:offset], dtype=np.uint8), count=count, bitorder="little")
    grid = np.zeros(shape, dtype=np.int32)
    grid[~omitted] = np.frombuffer(payload, dtype="<i2", offset=offset)
    total = sum(grid[1 + y:height - 1 + y:step, 1 + x:width - 1 + x:step] for x, y in support)
    np.copyto(grid[interior], neighbor_mean(total, len(support)), where=points)
    return grid


def zstd_comparison():
    library = find_library("zstd")
    if library is None:
        raise RuntimeError("The stencil compression benchmark requires libzstd")
    zstd = ctypes.CDLL(library)
    zstd.ZSTD_compressBound.argtypes = [ctypes.c_size_t]
    zstd.ZSTD_compressBound.restype = ctypes.c_size_t
    zstd.ZSTD_compress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int]
    zstd.ZSTD_compress.restype = ctypes.c_size_t
    zstd.ZSTD_decompress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]
    zstd.ZSTD_decompress.restype = ctypes.c_size_t
    zstd.ZSTD_isError.argtypes = [ctypes.c_size_t]
    zstd.ZSTD_isError.restype = ctypes.c_uint

    def compare(grid, omitted, decoded, checkerboard):
        step = 1 if checkerboard else 2
        skip = np.zeros(grid.shape, dtype=np.bool_)
        skip[1:-1:step, 1:-1:step] = omitted
        points = omitted[checkerboard_points(omitted.shape)] if checkerboard else omitted
        dense = b"\x00" + grid.astype("<i2").tobytes()
        stencil = b"\x01" + np.packbits(points, bitorder="little").tobytes() + grid[~skip].astype("<i2").tobytes()
        measurements = []
        for payload, expected in ((dense, grid), (stencil, decoded)):
            encoded_buffer = ctypes.create_string_buffer(zstd.ZSTD_compressBound(len(payload)))
            size = zstd.ZSTD_compress(encoded_buffer, len(encoded_buffer), payload, len(payload), 3)
            if zstd.ZSTD_isError(size):
                raise RuntimeError("Zstandard rejected the elevation payload")
            encoded = encoded_buffer.raw[:size]
            times = []
            for _ in range(11):
                start = perf_counter()
                buffer = ctypes.create_string_buffer(len(payload))
                if zstd.ZSTD_decompress(buffer, len(payload), encoded, size) != len(payload):
                    raise RuntimeError("Zstandard did not restore the elevation payload")
                restored = (decode_stencil(buffer.raw, grid.shape, checkerboard) if payload[0] else
                            np.frombuffer(buffer, dtype="<i2", offset=1).reshape(grid.shape))
                times.append((perf_counter() - start) * 1000)
            np.testing.assert_array_equal(restored, expected)
            measurements.extend((size, round(median(times[1:]), 3)))
        return tuple(measurements)

    return compare


def summarize(grid, height_error, slope_error, horizontal, compare, checkerboard):
    step = 1 if checkerboard else 2
    times = []
    for _ in range(11):
        start = perf_counter()
        omitted, predicted = omit(grid, height_error, slope_error, horizontal, checkerboard)
        times.append((perf_counter() - start) * 1000)
    height, width = grid.shape
    decoded = grid.copy()
    interior = decoded[1:height - 1:step, 1:width - 1:step]
    interior[omitted] = predicted[omitted]
    delta = decoded - grid
    boundary = max(np.abs(delta[[0, -1], :]).max(), np.abs(delta[:, [0, -1]]).max())
    signs = np.count_nonzero((decoded > 0) != (grid > 0))
    maximum = np.abs(delta).max()
    slope_change = max(np.abs(np.diff(delta, axis=0)).max(), np.abs(np.diff(delta, axis=1)).max())
    if boundary or signs or maximum > height_error or slope_change > slope_error:
        raise AssertionError("A reconstructed sample exceeded its plane, boundary, or slope limits")
    count = int(omitted.sum())
    candidates = omitted.size // 2 if checkerboard else omitted.size
    packed = min(2 * grid.size, (candidates + 7) // 8 + 2 * (grid.size - count))
    row = (int(grid.size), count, int(packed), int(maximum), int(slope_change), round(median(times[1:]), 3))
    return row + compare(grid, omitted, decoded, checkerboard) if compare else row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("grids", type=Path, nargs="+")
    parser.add_argument("--compare-zstd", action="store_true", help="compare dense and stencil Zstandard round trips")
    parser.add_argument("--checkerboard", action="store_true", help="sample alternating centers with four unchanged neighbors")
    args = parser.parse_args()
    output = csv.writer(sys.stdout)
    header = ("grid", "fit", "height_limit_m", "slope_limit_m_per_sample", "samples", "omitted",
              "packed_bytes", "max_error_m", "max_slope_change_m_per_sample", "bake_ms")
    compare = zstd_comparison() if args.compare_zstd else None
    if compare:
        header += ("dense_zstd_bytes", "dense_decode_ms", "stencil_zstd_bytes", "stencil_decode_ms")
    output.writerow(header)
    y, x = np.indices((257, 257))
    inputs = [("synthetic-tilted", 2 * x - y - 2000), ("synthetic-shelf", np.where(x < 128, -2000, -3000))]
    inputs.extend((path.stem, read_grid(path)) for path in args.grids)
    for label, grid in inputs:
        for horizontal in (False, True):
            for tolerance in (0, 1, 2):
                output.writerow((label, "horizontal" if horizontal else "affine", tolerance, tolerance,
                                 *summarize(grid, tolerance, tolerance, horizontal, compare, args.checkerboard)))


if __name__ == "__main__":
    main()
