#!/usr/bin/env python3
"""Summarize a chartplotter Chrome Trace file created with BBN_TERRAIN_TRACE."""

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


def summarize(trace):
    events = trace["traceEvents"]
    start = min((event["ts"] for event in events if event["name"] == "terrain_presentation_started"), default=None)
    by_stage = defaultdict(list)
    first_at = {}
    for event in events:
        if event["ph"] == "X":
            by_stage[event["name"]].append(event["dur"] / 1000)
        if start is not None and event["name"] in MILESTONES:
            elapsed = (event["ts"] - start) / 1000
            first_at[event["name"]] = min(elapsed, first_at.get(event["name"], elapsed))

    stages = {}
    for name, spans in sorted(by_stage.items()):
        spans.sort()
        stages[name] = {"count": len(spans), "sum_ms": sum(spans), "p50_ms": median(spans),
                        "p95_ms": spans[math.ceil(len(spans) * 0.95) - 1], "max_ms": spans[-1]}
    return {"dropped_events": trace["droppedEvents"], "presentation_ms": first_at, "stages": stages}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    args = parser.parse_args()
    report = summarize(json.loads(args.trace.read_text(encoding="utf-8")))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
