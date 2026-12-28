#!/usr/bin/env python3
"""Record matched X11 terrain sweeps and measure image changes after pan alignment."""

import argparse
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
import shlex
from statistics import median
import subprocess
import tempfile
import time

from viewer_options import viewer_options
from benchmark_world_relief import seed_source_cache
from render_world_relief import CASES, HEIGHT, VALIDATION_ERROR, WIDTH, wrapped


TILT = 65
EARTH_RADIUS = 6_378_137.0
VISIBILITY_MARKER = "\nNative visibility at "
PROFILE = re.compile(r"^Profile: (.*)$", re.MULTILINE)
VULKAN_FRAME = re.compile(r"^(\d+)\.(\d+)x(\d+)\.rgba$")


@dataclass(frozen=True)
class Sweep:
    metres_per_pixel: float
    steps: int
    pixel_step: int
    direction: str
    settle_seconds: float


def sweep_view(case, metres_per_pixel):
    half_lon = math.degrees(WIDTH * metres_per_pixel / (2 * EARTH_RADIUS))
    lat_center = math.asinh(math.tan(math.radians(case.lat))) * EARTH_RADIUS
    half_y = HEIGHT * metres_per_pixel / (2 * math.cos(math.radians(TILT)))
    south, north = (math.degrees(math.atan(math.sinh((lat_center + offset) / EARTH_RADIUS)))
                    for offset in (-half_y, half_y))
    bounds = wrapped(case.lon - half_lon), south, wrapped(case.lon + half_lon), north
    return "--view=" + ",".join(f"{value:.10f}" for value in bounds)


def xdotool(*args):
    return subprocess.run(["xdotool", *map(str, args)], capture_output=True, text=True,
                          check=True, timeout=12).stdout


def command_for(binary, case, cache, metres_per_pixel):
    return [binary, *viewer_options(binary), "--offline", "--basemap-only", "--cache-dir", cache,
            sweep_view(case, metres_per_pixel), "--size", f"{WIDTH}x{HEIGHT}", "--rotation", "0",
            "--tilt", str(TILT), "--profile", "--prefetch-nm", "0",
            "--prepare-jobs", "2"]


def aligned_change(previous, current, dx):
    """Compare equal world columns in a horizontal orthographic camera pan."""
    from PIL import ImageChops

    margin = 8
    left, right = max(0, -dx) + margin, min(WIDTH, WIDTH - dx) - margin
    first = previous.crop((left, margin, right, HEIGHT - margin))
    second = current.crop((left + dx, margin, right + dx, HEIGHT - margin))
    red, green, blue = ImageChops.difference(first, second).split()
    counts = ImageChops.lighter(ImageChops.lighter(red, green), blue).histogram()
    total = sum(counts)
    return {
        "mean_max_channel_delta": sum(level * count for level, count in enumerate(counts)) / total,
        "pixels_changed_over_8": sum(counts[9:]) / total,
    }


def window_region(window):
    fields = dict(line.split("=", 1) for line in xdotool("getwindowgeometry", "--shell", window).splitlines())
    x, y, width, height = (int(fields[key]) for key in ("X", "Y", "WIDTH", "HEIGHT"))
    if (width, height) != (WIDTH, HEIGHT):
        raise RuntimeError("Benchmark window dimensions changed")
    return x, y, x + width, y + height


def vulkan_frames(directory):
    return sorted((int(match[1]), int(match[2]), int(match[3]), path)
                  for path in directory.glob("*.rgba") if (match := VULKAN_FRAME.fullmatch(path.name)))


def consecutive_changes(directory, trace, frame_range, output):
    from PIL import Image

    by_frame = {event["args"]["value"]: event["ts"] for event in trace["traceEvents"]
                if event["name"] == "terrain_frame_capture"}
    first, last = frame_range
    previous = None
    changes = []
    largest = -1.0
    captured = vulkan_frames(directory)
    if [number for number, *_ in captured] != list(range(1, len(captured) + 1)) or len(captured) < last:
        raise RuntimeError(f"Missing consecutive Vulkan frames in {directory}")
    for number, width, height, path in captured[first - 1:last]:
        if (width, height) != (WIDTH, HEIGHT):
            raise RuntimeError(f"Unexpected capture dimensions in {path}")
        current = Image.frombytes("RGBA", (width, height), path.read_bytes()).convert("RGB")
        if previous is not None:
            change = aligned_change(previous, current, 0)
            changes.append({"frame": number, "since_previous_ms": (by_frame[number] - by_frame[number - 1]) / 1000,
                            **change})
            if change["pixels_changed_over_8"] > largest:
                previous.save(output / "vulkan-largest-change-before.png")
                current.save(output / "vulkan-largest-change-after.png")
                largest = change["pixels_changed_over_8"]
        previous = current
    return changes


def record(binary, cache, case, sweep, output, capture, replacement=None, consecutive=False):
    from PIL import ImageGrab

    output.mkdir(parents=True)
    logfile = output / "chartplotter.log"
    command = command_for(binary, case, cache, sweep.metres_per_pixel)
    frames = []
    replacement_frames = []
    replacement_range = None
    dump = output / "vulkan-frames"
    terrain_trace = output / "terrain-trace.json"
    env = dict(os.environ, CHART_API_TERRAIN_FRAME_CAPTURE=str(dump), CHART_API_TERRAIN_TRACE=str(terrain_trace)) if consecutive else None
    with logfile.open("w", encoding="utf-8") as log:
        print(shlex.join(map(str, command)), file=log, flush=True)
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=env)

        def trace():
            return logfile.read_text(encoding="utf-8", errors="replace")

        def wait_for(condition, message):
            deadline = time.monotonic() + 12
            while not condition():
                if process.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError(f"{message}: {logfile}")
                time.sleep(0.005)

        dragging = False
        try:
            window = xdotool("search", "--sync", "--limit", "1", "--onlyvisible", "--all",
                             "--pid", process.pid, "--name", "^BBN Chartplotter").strip()
            xdotool("windowfocus", "--sync", window)
            wait_for(lambda: "Relief draft first frame after" in trace(), "No draft terrain frame")

            if capture:
                region = window_region(window)

            def frame(previous_count):
                xdotool("key", "--delay", "0", "F9")
                wait_for(lambda: trace().count(VISIBILITY_MARKER) > previous_count,
                         "Camera position was not presented")
                if capture:
                    return ImageGrab.grab(region, xdisplay=os.environ["DISPLAY"]).convert("RGB")
                return None

            # Separate initial tile admission from the spatial morph. Changes
            # needed by the subsequent navigation remain part of the replay.
            time.sleep(sweep.settle_seconds)
            previous = frame(trace().count(VISIBILITY_MARKER))
            if previous is not None:
                previous.save(output / "000.png")

            if replacement is not None:
                replacement_dir = output / "source-refresh"
                replacement_dir.mkdir()
                previous.save(replacement_dir / "000.png")
                if (cache / "world-relief-v1" / "medium.grid").exists():
                    raise RuntimeError("Use a coarse-only source cache for the live worldwide installation")
                install_log = replacement_dir / "install.log"
                install = [binary, "--offline", "--cache-dir", cache, "--relief-resolution", "medium",
                           "--import-relief-world", replacement]
                first_frame = max(1, len(vulkan_frames(dump))) if consecutive else None
                with install_log.open("w", encoding="utf-8") as source_log:
                    print(shlex.join(map(str, install)), file=source_log, flush=True)
                    with subprocess.Popen(install, stdout=source_log, stderr=subprocess.STDOUT) as installer:
                        try:
                            start = time.monotonic()
                            deadline = start + 8
                            installed = None
                            while time.monotonic() < deadline:
                                current = frame(trace().count(VISIBILITY_MARKER))
                                elapsed = time.monotonic() - start
                                if installer.poll() == 0 and installed is None:
                                    installed = elapsed
                                    deadline = min(deadline, start + installed + 2.5)
                                if installer.returncode not in (0, None):
                                    raise RuntimeError(f"Worldwide grid installation failed: {install_log}")
                                change = aligned_change(previous, current, 0)
                                if change["mean_max_channel_delta"] > 0 or not replacement_frames:
                                    path = replacement_dir / f"{len(replacement_frames) + 1:03d}.png"
                                    current.save(path)
                                    replacement_frames.append({"file": path.name, "seconds": elapsed,
                                                               "installer_finished": installed is not None,
                                                               **change})
                                previous = current
                            if installed is None:
                                raise RuntimeError(f"Worldwide grid installation did not complete: {install_log}")
                        finally:
                            if installer.poll() is None:
                                installer.kill()
                if consecutive:
                    replacement_range = first_frame, len(vulkan_frames(dump))
                previous.save(output / "000.png")

            start_x = 64 if sweep.direction == "right" else WIDTH - 64
            displacement = sweep.pixel_step if sweep.direction == "right" else -sweep.pixel_step
            xdotool("mousemove", "--window", window, start_x, HEIGHT // 2, "mousedown", 1)
            dragging = True
            positions = list(range(1, sweep.steps + 1)) + list(range(sweep.steps - 1, -1, -1))
            previous_x = start_x
            for number, position in enumerate(positions, start=1):
                position_x = start_x + position * displacement
                before = trace().count(VISIBILITY_MARKER)
                xdotool("mousemove", "--window", window, position_x, HEIGHT // 2)
                current = frame(before)
                if current is not None:
                    current.save(output / f"{number:03d}.png")
                    frames.append(aligned_change(previous, current, position_x - previous_x))
                previous, previous_x = current, position_x
            xdotool("mouseup", 1)
            dragging = False
            if consecutive:
                for keys in (("equal",), ("q",), ("w",), ("s", "s", "s"), ("w", "w")):
                    before = trace().count(VISIBILITY_MARKER)
                    xdotool("key", "--delay", "0", *keys)
                    frame(before)
                    time.sleep(0.15)
            xdotool("key", "--delay", "0", "Escape")
            if process.wait(timeout=15) != 0:
                raise RuntimeError(f"Chartplotter failed to close: {logfile}")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            if dragging:
                subprocess.run(["xdotool", "mouseup", "1"], capture_output=True, timeout=3)
    final = trace()
    matches = PROFILE.findall(final)
    if not matches or VALIDATION_ERROR.search(final):
        raise RuntimeError(f"Invalid benchmark runtime log: {logfile}")
    profile = {name: float(value) for name, value in re.findall(r"(\w+)=([\d.e+-]+)", matches[-1])}
    consecutive_refresh = []
    if replacement_range:
        consecutive_refresh = consecutive_changes(dump, json.loads(terrain_trace.read_text(encoding="utf-8")),
                                                  replacement_range, replacement_dir)
    return {"profile": profile, "image_steps": frames, "source_refresh": replacement_frames,
            "consecutive_source_refresh": consecutive_refresh}


def summary(results):
    lines = ["| View | Build | CPU frame p95 (ms) | GPU mean (ms) | Terrain upload (MiB) | "
             "Median aligned RGB delta | Median changed pixels | Largest step |",
             "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for name, builds in results.items():
        for build, value in builds.items():
            timing = value["timing"]["profile"]
            steps = value["images"]["image_steps"]
            delta = median(step["mean_max_channel_delta"] for step in steps)
            changed = median(step["pixels_changed_over_8"] for step in steps) * 100
            largest = max(step["pixels_changed_over_8"] for step in steps) * 100
            gpu = timing.get("gpu_render_ms")
            gpu_label = "—" if gpu is None else f"{gpu:.2f}"
            lines.append(f"| {name} | {build} | {timing['cpu_p95_ms']:.2f} | {gpu_label} | "
                         f"{timing['relief_upload_mib']:.3f} | {delta:.3f} | {changed:.2f}% | {largest:.2f}% |")
    refresh = [(name, build, value["images"]["source_refresh"])
               for name, builds in results.items()
               for build, value in builds.items() if value["images"]["source_refresh"]]
    if refresh:
        lines.extend(["", "| View | Build | Distinct live frames | Largest change |",
                      "| --- | --- | ---: | ---: |"])
        for name, build, frames in refresh:
            largest = max(frame["pixels_changed_over_8"] for frame in frames) * 100
            lines.append(f"| {name} | {build} | {len(frames)} | {largest:.2f}% |")
    for name, builds in results.items():
        frames = builds["candidate"]["images"]["consecutive_source_refresh"]
        if frames:
            largest = max(frame["pixels_changed_over_8"] for frame in frames) * 100
            lines.extend(["", f"{name} source replacement recorded {len(frames) + 1} consecutive Vulkan frames. "
                               f"The largest adjacent change affected {largest:.2f}% of compared pixels."])
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path, help="earlier terrain renderer")
    parser.add_argument("candidate", type=Path, help="candidate terrain renderer")
    parser.add_argument("output", type=Path, help="new report directory")
    parser.add_argument("--baseline-cache-dir", type=Path, required=True)
    parser.add_argument("--candidate-cache-dir", type=Path, required=True)
    parser.add_argument("--view", choices=[case.name for case in CASES], action="append")
    parser.add_argument("--metres-per-pixel", type=float, default=1450)
    parser.add_argument("--steps", type=int, default=36, help="number of horizontal steps in each direction")
    parser.add_argument("--pixel-step", type=int, default=8)
    parser.add_argument("--direction", choices=["left", "right"], default="right",
                        help="initial direction of the mouse drag")
    parser.add_argument("--install-world-grid", type=Path, help="capture an in-session medium world grid installation")
    parser.add_argument("--consecutive-vulkan", action="store_true",
                        help="save every presented candidate frame during the separate image replay")
    parser.add_argument("--settle-seconds", type=float, default=1.25,
                        help="wait after the first draft frame before starting the sweep")
    args = parser.parse_args()
    if not 6 <= args.pixel_step <= 32 or args.steps < 4 or args.steps * args.pixel_step > WIDTH - 128:
        parser.error("choose a 6–32 pixel step and at least four steps that fit within the window")
    if not math.isfinite(args.metres_per_pixel) or not 100 <= args.metres_per_pixel <= 5000:
        parser.error("choose 100–5000 projected metres per pixel")
    if not math.isfinite(args.settle_seconds) or not 0 <= args.settle_seconds <= 30:
        parser.error("choose a settling delay between zero and 30 seconds")

    builds = {
        "baseline": (args.baseline.resolve(strict=True), args.baseline_cache_dir.resolve(strict=True)),
        "candidate": (args.candidate.resolve(strict=True), args.candidate_cache_dir.resolve(strict=True)),
    }
    if builds["baseline"][1] == builds["candidate"][1]:
        parser.error("use separate caches with the same original terrain sources")
    cases = [case for case in CASES if case.name in (args.view or ["hawaii"])]
    sweep = Sweep(args.metres_per_pixel, args.steps, args.pixel_step, args.direction, args.settle_seconds)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    results = {}
    for index, case in enumerate(cases):
        results[case.name] = {}
        ordered = tuple(builds.items())
        if index % 2:
            ordered = tuple(reversed(ordered))
        for name, (binary, cache) in ordered:
            target = output / case.name / name
            print(f"{case.name} {name}", flush=True)
            timing = record(binary, cache, case, sweep, target / "timing", False)
            consecutive = args.consecutive_vulkan and name == "candidate"
            if args.install_world_grid:
                replacement = args.install_world_grid.resolve(strict=True)
                with tempfile.TemporaryDirectory(dir=output, prefix="refresh-") as temporary:
                    trial = Path(temporary) / "cache"
                    seed_source_cache(cache, trial)
                    images = record(binary, trial, case, sweep, target / "images", True, replacement, consecutive)
            else:
                images = record(binary, cache, case, sweep, target / "images", True, consecutive=consecutive)
            results[case.name][name] = {"timing": timing, "images": images}
    report = {"metres_per_pixel": args.metres_per_pixel, "tilt": TILT, "steps_per_direction": args.steps,
              "pixels_per_step": args.pixel_step, "initial_drag": args.direction,
              "settle_seconds": args.settle_seconds, "scenarios": results}
    (output / "metrics.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    (output / "summary.md").write_text(summary(results), encoding="utf-8")


if __name__ == "__main__":
    main()
