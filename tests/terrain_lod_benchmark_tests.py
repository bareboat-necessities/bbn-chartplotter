#!/usr/bin/env python3
"""Check projected error accounting on synthetic elevation crops."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from benchmark_terrain_lod import Patch, SIDE, compare, error


ROOT = Patch(0, 0, SIDE - 1)
PEAK = 80


def spike(x, y):
    heights = [0] * (SIDE * SIDE)
    heights[y * SIDE + x] = PEAK
    return heights


class TerrainLodBenchmarkTests(unittest.TestCase):
    def test_non_knot_spike_on_final_row_final_column_and_interior(self):
        for point in ((17, SIDE - 1), (SIDE - 1, 17), (17, 17)):
            with self.subTest(point=point):
                self.assertEqual(error(ROOT, spike(*point), 1.0), (PEAK, PEAK ** 2))

    def test_corner_spike_affects_interpolation_at_nearby_samples(self):
        for x in (0, SIDE - 1):
            for y in (0, SIDE - 1):
                with self.subTest(x=x, y=y):
                    maximum, squared = error(ROOT, spike(x, y), 1.0)
                    self.assertEqual(maximum, 70)
                    self.assertGreater(squared, maximum ** 2)

    def test_both_patches_see_shared_edge_peaks_but_only_one_owns_rms_samples(self):
        left, right, lower, _ = ROOT.children()
        for point, neighbour in (((128, 1), right), ((1, 128), lower)):
            with self.subTest(point=point):
                heights = spike(*point)
                self.assertEqual(error(left, heights, 1.0), (PEAK, 0))
                self.assertEqual(error(neighbour, heights, 1.0), (PEAK, PEAK ** 2))
                squared = sum(error(patch, heights, 1.0)[1] for patch in ROOT.children())
                self.assertEqual(squared, PEAK ** 2)

    def test_shared_edge_peak_survives_even_when_finer_neighbour_fits_it_exactly(self):
        coarse = Patch(0, 0, 64)
        fine = Patch(64, 0, 32)
        heights = spike(64, 1)
        self.assertEqual(error(coarse, heights, 1.0), (PEAK, 0))
        self.assertEqual(error(fine, heights, 1.0), (0, 0))

    def test_planar_field_has_no_error(self):
        heights = tuple(2 * x - 5 * y + 10 for y in range(SIDE) for x in range(SIDE))
        self.assertEqual(error(ROOT, heights, 1.0), (0, 0))

    def test_curved_field_detects_subgrid_error(self):
        heights = tuple(x * x + y * y for y in range(SIDE) for x in range(SIDE))
        maximum, squared = error(ROOT, heights, 1.0)
        self.assertEqual(maximum, 32)
        self.assertGreater(squared, 0)

    def test_mixed_land_water_has_error_at_displaced_shore(self):
        heights = tuple((x - 125) * (12 if x < 125 else 2)
                        for y in range(SIDE) for x in range(SIDE))
        maximum, squared = error(ROOT, heights, 1.0)
        self.assertEqual(maximum, 18.75)
        expected_deltas = (3.75, 7.5, 11.25, 15, 18.75, 12.5, 6.25)
        self.assertEqual(squared, SIDE * sum(delta * delta for delta in expected_deltas))

    def test_strict_projected_selection_keeps_peripheral_errors_below_target(self):
        results = {row[0]: row[1:] for row in compare(spike(253, 1), 30, 2, 65_536)}
        _, _, _, _, strict_peak, _, _, _ = results["strict-projected-error"]
        _, _, _, _, weighted_peak, _, _, _ = results["projected-error"]
        self.assertLessEqual(strict_peak, 2)
        self.assertGreater(weighted_peak, 2)


if __name__ == "__main__":
    unittest.main()
