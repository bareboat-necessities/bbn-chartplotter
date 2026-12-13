#!/usr/bin/env python3
"""Check frame attribution and phase boundaries for terrain benchmark traces."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from analyze_terrain_trace import summarize


def event(name, timestamp, frame=None, *, duration=None, value=0):
    args = {"value": value}
    if frame is not None:
        args["frame"] = frame
    if duration is None:
        return {"name": name, "ts": timestamp, "ph": "i", "args": args}
    return {"name": name, "ts": timestamp, "ph": "X", "dur": duration, "args": args}


class TerrainTraceAnalysisTests(unittest.TestCase):
    def test_ignores_crossing_frame_and_attributes_gpu_readback_to_original_frame(self):
        events = [
            event("terrain_presentation_started", 1000, 1),
            event("terrain_frame_presented", 1500, 1, value=1),
            event("renderer_frame", 1600, 2, duration=3000),
            event("terrain_frame_presented", 4700, 2, value=2),
            event("first_settled_terrain_frame", 4700, 2),
            event("renderer_frame", 4800, 3, duration=2000),
            event("terrain_frame_presented", 6900, 3, value=4),
            event("terrain_gpu_render_us", 8000, 1, value=350),
            event("terrain_gpu_render_us", 9000, 3, value=600),
            event("renderer_frame", 9500, 4, duration=1000),
        ]
        phases = summarize({"droppedEvents": 0, "traceEvents": events})["frame_phases"]
        self.assertEqual(phases["first_settled_frame"], 2)
        startup, settled = phases["startup"], phases["post_settlement"]
        self.assertEqual(startup["count"], 1)
        self.assertEqual(startup["metrics"]["gpu_render_ms"]["p50"], 0.35)
        self.assertEqual(settled["count"], 1)
        self.assertEqual(settled["metrics"]["gpu_render_ms"]["p50"], 0.6)
        self.assertEqual(settled["stage_ms_per_frame"]["renderer_frame"]["p50"], 2.0)

    def test_selected_range_sums_repeated_spans_and_counts_missing_work(self):
        events = [
            event("gpu_descriptor_update", 50, 1, duration=5000),
            event("terrain_frame_presented", 6000, 1, value=2),
            event("gpu_descriptor_update", 6050, 2, duration=1000),
            event("gpu_descriptor_update", 7100, 2, duration=2000),
            event("terrain_frame_presented", 9200, 2, value=4),
            event("terrain_frame_presented", 9250, 3, value=5),
            event("worker_queue_wait", 200, duration=700),
        ]
        summary = summarize({"droppedEvents": 4, "traceEvents": events}, (2, 3))
        self.assertNotIn("frame_phases", summary)
        self.assertEqual(summary["dropped_events"], 4)
        self.assertEqual(summary["stages"]["worker_queue_wait"]["p99_ms"], 0.7)
        selected = summary["selected_frames"]
        self.assertEqual(selected["count"], 2)
        stage = selected["stage_ms_per_frame"]["gpu_descriptor_update"]
        self.assertEqual((stage["frames_with_work"], stage["p50"], stage["p95"]), (1, 1.5, 3.0))
        self.assertNotIn("gpu_render_ms", selected["metrics"])


if __name__ == "__main__":
    unittest.main()
