#!/usr/bin/env python3
"""Measure repeated offline terrain rendering on the device running this tool."""

import argparse
import json
from pathlib import Path
import platform
import re
from statistics import median

from render_world_relief import CASES, capture, run, stress_viewport


PROFILE_METRICS = (
    "cpu_p50_ms",
    "cpu_p95_ms",
    "cpu_p99_ms",
    "gpu_render_ms",
    "geometry_peak_mib",
    "relief_upload_mib",
)


def board_model():
    try:
        return Path("/proc/device-tree/model").read_bytes().rstrip(b"\0\n").decode("utf-8")
    except (OSError, UnicodeError):
        return None


def make_summary(results, model):
    rows = ["| View | Process wall (s) | First draft (ms) | First detail (ms) | CPU p50 (ms) | CPU p95 (ms) | "
            "CPU p99 (ms) | GPU mean (ms) | Peak geometry (MiB) | Relief uploads (MiB) |",
            "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for view, samples in results.items():
        wall = median(sample["wall_seconds"] for sample in samples)
        draft = median(sample["relief_events_seconds"]["draft first frame"] * 1000 for sample in samples)
        detail_times = [sample["relief_events_seconds"]["detail first frame"] * 1000 for sample in samples
                        if "detail first frame" in sample["relief_events_seconds"]]
        detail = f"{median(detail_times):.2f}" if detail_times else "—"
        profiles = []
        for metric in PROFILE_METRICS:
            values = [float(sample["renderer"][metric]) for sample in samples if metric in sample["renderer"]]
            profiles.append(f"{median(values):.2f}" if values else "—")
        rows.append(f"| {view} | {wall:.3f} | {draft:.2f} | {detail} | " + " | ".join(profiles) + " |")
    return (
        "# Offline worldwide relief benchmark\n\n"
        f"Device {model or platform.machine()}. Entries are medians of individual runs. "
        "Frame percentiles are calculated per run before taking their median. "
        "Process wall time includes application startup, snapshot writing and teardown.\n\n"
        + "\n".join(rows) + "\n"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plotter", type=Path)
    parser.add_argument("output", type=Path, help="new output directory")
    parser.add_argument("--cache-dir", required=True, type=Path, help="benchmark cache with an installed world grid")
    parser.add_argument("--view", choices=[case.name for case in CASES], action="append",
                        help="choose a benchmark viewpoint; repeat to select more")
    parser.add_argument("--runs", type=int, default=5, help="independent process launches per view")
    parser.add_argument("--frames", type=int, default=120, help="number of settled frames to present per launch")
    parser.add_argument("--expect-pi", action="store_true", help="require a physical Raspberry Pi 4 or 5 and V3DV")
    parser.add_argument("--stress", action="store_true", help="also replay an interactive pan, zoom, rotation and tilt burst")
    args = parser.parse_args()
    if not 1 <= args.runs <= 30 or not 1 <= args.frames <= 600:
        parser.error("choose 1–30 runs and 1–600 frames")
    model = board_model()
    if args.expect_pi and (platform.machine() != "aarch64" or not re.match(r"Raspberry Pi [45]\b", model or "")):
        parser.error("the kernel device tree must identify a Raspberry Pi 4 or 5 running arm64")

    binary = args.plotter.resolve(strict=True)
    cache = args.cache_dir.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    for directory in ("images", "logs"):
        (output / directory).mkdir()
    status, _ = run([binary, "--offline", "--cache-dir", cache, "--relief-cache-status"],
                    output / "logs/cache-status.log")
    selected = set(args.view or ())
    cases = tuple(case for case in CASES if not selected or case.name in selected)
    results = {case.name: [] for case in cases}
    for repetition in range(args.runs):
        for case in cases if repetition % 2 == 0 else reversed(cases):
            sample = capture(binary, case, f"benchmark-{repetition + 1}", cache, output, frames=args.frames)
            if "draft first frame" not in sample["relief_events_seconds"]:
                raise RuntimeError("No draft terrain was presented. Install the offline world grid in the benchmark cache.")
            if args.expect_pi and not re.match(r"^(?:Broadcom )?V3D", sample["vulkan_device"] or "", re.I):
                raise RuntimeError("The renderer did not use the Pi's native V3DV hardware device.")
            results[case.name].append(sample)
    if args.stress:
        stress_viewport(binary, cases[0], cache, output / "logs/viewport-stress.log")
    report = {
        "model": model,
        "kernel": platform.release(),
        "architecture": platform.machine(),
        "os": platform.freedesktop_os_release().get("PRETTY_NAME"),
        "settled_frames_per_run": args.frames,
        "cache_status": status.splitlines(),
        "view_bounds": {case.name: case.view() for case in cases},
        "scenarios": results,
    }
    (output / "metrics.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    (output / "summary.md").write_text(make_summary(results, model), encoding="utf-8")


if __name__ == "__main__":
    main()
