#!/usr/bin/env python3
"""Replay fully prepared vector charts on a private display or Mesa headless Vulkan.

Apply tools/vector_motion_profile.patch and build the viewer first. Use a
private, populated cache. See docs/vector-transitions.md for the fixtures.
"""
import argparse
import math
import os
from pathlib import Path
import subprocess


def replay(args):
    provider, lon, lat, scale, zoom = {
        "ny": ("noaa", -73.98, 40.65, 50000, "-"),
        "baltic": ("openseamap", 20, 62.5, 2200000, "+"),
        "amsterdam": ("openseamap", 4.89, 52.38, 9750, "-" * 2),
    }[args.region]
    undo = ("+" if zoom[0] == "-" else "-") * len(zoom)
    pan = ["R" * 8, "L" * 8]
    groups = {"ny": [zoom, undo, *pan], "baltic": [zoom, undo, zoom],
              "amsterdam": [zoom, *pan, undo]}[args.region]
    radius = 6378137
    y = math.asinh(math.tan(math.radians(lat)))
    pixel = scale * 0.00028 / math.cos(math.radians(lat)) / radius
    dx = math.degrees(480 * pixel)
    def latitude(offset):
        return math.degrees(math.atan(math.sinh(y + offset * pixel)))

    box = f"{lon-dx},{latitude(-300)},{lon+dx},{latitude(300)}"
    cmd = [args.viewer, "--cache-dir", args.cache, "--chart-provider", provider, "--view", box,
           "--size", "960x600", "--no-relief", "--no-basemap", "--msaa", "1", "--prepare-jobs", "3", "--profile"]
    if not args.online:
        cmd.append("--offline")
    env = dict(os.environ, CHART_API_VECTOR_REPLAY="".join(groups))
    if args.headless:
        env.update(SDL_VIDEODRIVER="dummy", LD_PRELOAD=str(args.headless.resolve()))
    try:
        run = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    except subprocess.TimeoutExpired as err:
        if args.log:
            args.log.write_bytes(err.stdout or b"")
        raise SystemExit("No complete starting frame or replay timeout. Check the patch and cache.") from err
    log = run.stdout.decode(errors="replace")
    if args.log:
        args.log.write_text(log)
    if run.returncode:
        raise SystemExit(f"Viewer exited with {run.returncode}\n{log[-1000:]}")
    events, samples = [], []
    for line in log.splitlines():
        if line.startswith("VectorKey "):
            _, start, key = line.split()
            events.append((float(start), key))
        if line.startswith("VectorFrame "):
            samples.append(tuple(map(float, line.split()[1:])))
    if "".join(key for _, key in events) != "".join(groups):
        raise SystemExit("Incomplete input replay")
    initial = next((f for f in samples if f[-1] and f[0] < events[0][0]), None)
    if not initial:
        raise SystemExit("No complete frame before the first input")
    _, x, y, pixel, _, _ = initial
    position = 0
    complete = True
    for group in groups:
        for key in group:
            x += 72 * pixel * ((key == "R") - (key == "L"))
            pixel *= 2 ** (0.5 * ((key == "-") - (key == "+")))
            position += 1
        start = events[position-1][0]
        end = events[position][0] if position < len(events) else start + 1200
        hit = next((at for at, cx, cy, step, band, ready in samples
                    if start <= at < end and ready and abs(step-pixel) < 1e-6 and
                    math.hypot(cx-x, cy-y) < 0.01), None)
        print(group, "incomplete" if hit is None else f"{hit-start:.1f} ms")
        complete &= hit is not None
    if not complete:
        raise SystemExit("At least one gesture did not reach complete coverage in time")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("cache", type=Path)
    parser.add_argument("region", choices=("ny", "baltic", "amsterdam"))
    parser.add_argument("--online", action="store_true")
    parser.add_argument("--log", type=Path)
    parser.add_argument("--headless", type=Path, help="Path to the built benchmark_headless.so")
    replay(parser.parse_args())
