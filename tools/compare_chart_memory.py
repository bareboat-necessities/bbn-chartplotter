#!/usr/bin/env python3
"""Pair two Linux Release builds on local inputs. Run under Xvfb or headless Vulkan."""
import argparse
import json
import os
from pathlib import Path
import re
from statistics import median
import subprocess
import time


def measure(command, log, replay=False):
    env = os.environ.copy()
    # Either executable may predate the environment variable rename.
    for name in ("CHART_API_BENCHMARK_REPLAY", "BBN_BENCHMARK_REPLAY"):
        env.pop(name, None)
        if replay:
            env[name] = "1"
    samples = []
    start = time.monotonic()
    with log.open("w") as stream:
        print(*command, file=stream, flush=True)
        with subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT, env=env) as child:
            while True:
                pid, status, usage = os.wait4(child.pid, os.WNOHANG)
                if pid:
                    child.returncode = os.waitstatus_to_exitcode(status)
                    break
                try:
                    with open(f"/proc/{child.pid}/smaps_rollup") as rollup:
                        memory = {line.split(":")[0]: int(line.split()[1]) for line in rollup
                                  if line.startswith(("Rss:", "Pss:"))}
                    samples.append((memory["Rss"], memory["Pss"]))
                except (KeyError, ProcessLookupError, FileNotFoundError):
                    pass
                time.sleep(0.05)
    elapsed = time.monotonic() - start
    if child.returncode or not samples:
        raise RuntimeError(f"Measurement failed, see {log}")
    # Drop the startup half and final shutdown sample for resident estimates.
    steady = samples[len(samples) // 2:-1] or samples
    stats = dict(seconds=elapsed, maxrss=usage.ru_maxrss, sampled_peak_pss=max(x[1] for x in samples),
                 rss=median(x[0] for x in steady), pss=median(x[1] for x in steady), samples=len(samples))
    text = log.read_text()
    if replay and text.count("Replay key ") != 30:
        raise RuntimeError("Incomplete input replay. Use benchmark_headless.cpp and at least 100 frames.")
    for label in ("decoded charts", "decoded basemaps", "preparation", "GPU geometry", "GPU textures",
                  "GPU staging", "terrain height tiles"):
        match = re.search(r"^  " + label + r" \d+/(\d+) KiB", text, re.M)
        if match:
            stats[label] = int(match[1])
    runs = re.findall(r"point triangles (\d+), metadata runs (\d+), largest batch (\d+), peak run storage (\d+)", text)
    if runs:
        triangles, counts, batches, retained = zip(*(map(int, row) for row in runs))
        stats.update(point_triangles=sum(triangles), point_runs=sum(counts), largest_batch=max(batches),
                     largest_run_capacity_bytes=max(retained))
    match = re.search(r"current/peak KiB CPU \d+/(\d+), preparation \d+/(\d+), Vulkan \d+/(\d+)", text)
    if match:
        stats.update(zip(("managed_cpu", "managed_preparation", "managed_vulkan"), map(int, match.groups())))
    for key in ("avg_draws", "avg_terrain_triangles", "cpu_p50_ms", "cpu_p95_ms", "gpu_p50_ms", "tile_ms", "record_ms", "vector_upload_bytes"):
        match = re.search(r"\b" + key + r"=([0-9.e+-]+)", text)
        if match:
            stats[key] = float(match[1])
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("before", "after", "inputs", "basemap_cache", "output"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--frames", type=int, default=100)
    parser.add_argument("--replay", action="store_true", help="also drive input with benchmark_headless.cpp")
    parser.add_argument("--world-only", action="store_true", help="only measure the OSM and terrain views")
    args = parser.parse_args()
    if args.world_only and args.replay:
        parser.error("--replay needs the New York cells")
    args.output.mkdir(parents=True, exist_ok=False)
    ny = sorted(args.inputs.glob("US*/**/*.000"))
    lahn = sorted(args.inputs.glob("Lahn/**/*.000"))
    if not args.world_only and (len(ny) != 3 or len(lahn) != 1):
        parser.error("expected three New York cells and one Lahn cell")
    views = {
        "ny": ("-74.046,40.679,-73.975,40.718", ["--no-relief", *ny]),
        "lahn": ("7.595,50.294,7.656,50.325", ["--no-relief", *lahn]),
        "osm": ("-74.18,40.53,-73.77,40.84", ["--no-relief", "--basemap-only"]),
        "terrain": ("-165,53,-136,64", ["--basemap-only", "--tilt", "68"]),
    }
    if args.world_only:
        views = {name: views[name] for name in ("osm", "terrain")}
    if args.replay:
        views["motion"] = views["ny"]
    results = []
    common = ["--catalogue", args.inputs.resolve() / "PC.zip", "--offline", "--prepare-jobs", "2", "--profile"]
    failures = []
    pair = [("before", args.before.resolve()), ("after", args.after.resolve())]
    for i in range(args.repeat):
        for version, binary in pair[::(-1 if i % 2 else 1)]:
            folder = args.output.resolve() / f"{version}-{i}"
            folder.mkdir()
            enc = folder / "cache"
            runs = [] if args.world_only else [("prep", ["--cache-dir", enc, "--prepare-only", *lahn, *ny])]
            for name, (bounds, options) in views.items():
                cache = {"osm": args.basemap_cache, "terrain": folder / "world"}.get(name, enc)
                runs.append((name, ["--cache-dir", cache, "--prefetch-nm", "0", "--view=" + bounds,
                                    "--size", "960x640", "--frames", str(args.frames),
                                    "--snapshot", folder / (name + ".png"), *options]))
            for name, options in runs:
                data = measure([binary, *common, *options], folder / (name + ".log"), name == "motion")
                row = dict(version=version, repeat=i, case=name, **data)
                results.append(row)
                print(json.dumps(row), flush=True)
                (args.output / "samples.json").write_text(json.dumps(results, indent=2) + "\n")
        for name in views:
            images = [(args.output / f"{v}-{i}" / (name + ".png")).read_bytes() for v, _ in pair]
            if images[0] != images[1]:
                failures.append((name, i))
            print(name, "identical" if images[0] == images[1] else "different", flush=True)
    if failures:
        raise SystemExit(f"Snapshot differences: {failures}")


if __name__ == "__main__":
    main()
