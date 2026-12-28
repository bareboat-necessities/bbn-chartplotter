#!/usr/bin/env python3
"""Summarize a chartplotter Chrome Trace file created with CHART_API_TERRAIN_TRACE."""

import argparse
from collections import defaultdict
import json
import math
from pathlib import Path
from statistics import median


MILESTONES = (
    "first_coarse_terrain_frame",
    "first_regional_contribution_frame",
    "first_admitted_regional_frame",
    "first_settled_terrain_frame",
)

FRAME_COUNTERS = {
    "terrain_frame_presented": "visible_terrain_patches",
    "terrain_draw_calls": "terrain_draw_calls",
    "terrain_submitted_triangles": "terrain_submitted_triangles",
    "terrain_gpu_render_us": "gpu_render_ms",
}


def distribution(samples):
    values = sorted(samples)
    return {"count": len(values), "sum": sum(values), "p50": median(values),
            "p95": values[math.ceil(len(values) * 0.95) - 1],
            "p99": values[math.ceil(len(values) * 0.99) - 1], "max": values[-1]}


def summarize(trace, frame_range=None):
    events = trace["traceEvents"]
    start = min((event["ts"] for event in events if event["name"] == "terrain_presentation_started"), default=None)
    by_stage = defaultdict(list)
    stages_by_frame = defaultdict(lambda: defaultdict(float))
    counters_by_frame = defaultdict(dict)
    first_at = {}
    first_settled = None
    for event in events:
        name = event["name"]
        frame = event["args"].get("frame")
        if event["ph"] == "X":
            duration = event["dur"] / 1000
            by_stage[name].append(duration)
            if frame is not None:
                stages_by_frame[frame][name] += duration
        if start is not None and name in MILESTONES:
            elapsed = (event["ts"] - start) / 1000
            first_at[name] = min(elapsed, first_at.get(name, elapsed))
        if frame is not None and name == "first_settled_terrain_frame":
            first_settled = min(frame, first_settled) if first_settled is not None else frame
        if frame is not None and name in FRAME_COUNTERS:
            value = event["args"]["value"]
            counters_by_frame[frame][FRAME_COUNTERS[name]] = value / 1000 if name == "terrain_gpu_render_us" else value

    stages = {}
    for name, spans in sorted(by_stage.items()):
        stats = distribution(spans)
        stages[name] = {key if key == "count" else f"{key}_ms": value for key, value in stats.items()}

    presented = sorted(frame for frame, metrics in counters_by_frame.items() if "visible_terrain_patches" in metrics)
    stage_names = sorted({name for frame in presented for name in stages_by_frame.get(frame, {})})

    def summarize_frames(frames):
        if not frames:
            return {"count": 0}
        per_frame_stages = {}
        for name in stage_names:
            samples = [stages_by_frame.get(frame, {}).get(name) for frame in frames]
            stats = distribution([value if value is not None else 0.0 for value in samples])
            per_frame_stages[name] = {**stats, "frames_with_work": sum(value is not None for value in samples)}
        metrics = defaultdict(list)
        for frame in frames:
            for name, value in counters_by_frame[frame].items():
                metrics[name].append(value)
        return {"count": len(frames), "first": frames[0], "last": frames[-1], "stage_ms_per_frame": per_frame_stages,
                "metrics": {name: distribution(samples) for name, samples in sorted(metrics.items())}}

    report = {"dropped_events": trace["droppedEvents"], "presentation_ms": first_at, "stages": stages}
    if first_settled is not None:
        report["frame_phases"] = {
            "first_settled_frame": first_settled,
            "startup": summarize_frames([frame for frame in presented if frame < first_settled]),
            "post_settlement": summarize_frames([frame for frame in presented if frame > first_settled]),
        }
    if frame_range is not None:
        first, last = frame_range
        report["selected_frames"] = summarize_frames([frame for frame in presented if first <= frame <= last])
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--frame-range", nargs=2, type=int, metavar=("FIRST", "LAST"),
                        help="include a summary of the presented frames in this inclusive range")
    args = parser.parse_args()
    if args.frame_range is not None and not 0 < args.frame_range[0] <= args.frame_range[1]:
        parser.error("--frame-range requires 0 < FIRST <= LAST")
    report = summarize(json.loads(args.trace.read_text(encoding="utf-8")), args.frame_range)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
