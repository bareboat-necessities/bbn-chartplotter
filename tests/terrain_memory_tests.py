#!/usr/bin/env python3
"""Check the final resource ledger independently of sampled viewer state."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from stress_terrain_memory import shutdown_counts


CLEAN = """Managed estimates, current/peak KiB CPU 0/54, preparation 0/18, Vulkan 0/98 | cache 712/730 KiB disk current/peak
Reservations 0 pending, 31 rejected, 0 cancelled | eviction 22 completed, 31 requests
Preparation 0 running, 0 waiting for capacity, 1/1 worker limit | queued 0 0 0 (highest priority first) | window results 0/2 current/peak
"""
PROFILE = "\nProfile: frames=169\n"


class TerrainMemoryTests(unittest.TestCase):
    def test_uses_only_shutdown_report(self):
        active = CLEAN.replace("CPU 0/", "CPU 35/").replace("Vulkan 0/", "Vulkan 40/")
        self.assertFalse(any(shutdown_counts(active + PROFILE + CLEAN).values()))
        self.assertEqual(shutdown_counts(CLEAN + PROFILE + active)["vulkan_kib"], 40)

    def test_missing_final_diagnostics(self):
        for suffix in ("", PROFILE, PROFILE + CLEAN.split(" | window")[0]):
            with self.assertRaises(RuntimeError):
                shutdown_counts(CLEAN + suffix)

    def test_pending_work(self):
        final = CLEAN.replace("queued 0 0 0", "queued 1 0 2").replace("results 0/", "results 1/")
        counts = shutdown_counts(PROFILE + final)
        self.assertEqual((counts["jobs_queued"], counts["queued_results"]), (3, 1))


if __name__ == "__main__":
    unittest.main()
