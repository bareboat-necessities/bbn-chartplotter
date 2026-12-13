#!/usr/bin/env python3
"""Measure repeated offline terrain rendering on the device running this tool."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
from statistics import median
import subprocess
import tempfile

from benchmark_preparation import copy_inputs
from render_world_relief import (
    CASES, MORE_CASES, HEIGHT, TILT, WIDTH, capture, replay_contact_sheet, run, stress_viewport,
    verify_hawaii_surface,
)


SOURCE_DIRECTORIES = ("noaa", "providers", "portrayal", "relief-v1", "world-relief-v1")


PROFILE_METRICS = (
    "cpu_p50_ms",
    "cpu_p95_ms",
    "cpu_p99_ms",
    "gpu_render_ms",
    "gpu_p50_ms",
    "gpu_p95_ms",
    "gpu_p99_ms",
    "avg_draws",
    "avg_terrain_triangles",
    "geometry_peak_mib",
    "relief_upload_mib",
)


def board_model():
    try:
        return Path("/proc/device-tree/model").read_bytes().rstrip(b"\0\n").decode("utf-8")
    except (OSError, UnicodeError):
        return None


def optional_command(*args):
    try:
        result = subprocess.run(args, capture_output=True, text=True, timeout=5)
        return result.stdout.strip() if result.returncode == 0 else ""
    except (OSError, subprocess.TimeoutExpired):
        return ""


def graphics_details():
    screen = re.search(r"^Screen \d+:.* current (\d+) x (\d+)", optional_command("xrandr", "--current"), re.MULTILINE)
    display = {"width": int(screen[1]), "height": int(screen[2]), "source": "xrandr"} if screen else None
    drivers = {}
    summary = optional_command("vulkaninfo", "--summary")
    for section in re.split(r"^GPU\d+:\s*$", summary, flags=re.MULTILINE)[1:]:
        fields = dict(re.findall(r"^\s*(deviceName|apiVersion|driverVersion|driverID|driverName|driverInfo)\s*=\s*(.+)$",
                                 section, re.MULTILINE))
        name = fields.pop("deviceName", None)
        if name:
            drivers[name] = fields
    return display, drivers


def host_details(cache, output):
    def read_fields(path, pattern):
        try:
            return re.findall(pattern, Path(path).read_text(encoding="utf-8"), re.MULTILINE)
        except OSError:
            return []

    def mount_for(path):
        return optional_command("findmnt", "--target", path, "--noheadings", "--output", "SOURCE,FSTYPE") or None

    policies = []
    for policy in sorted(Path("/sys/devices/system/cpu/cpufreq").glob("policy*")):
        try:
            policies.append({
                "cpus": (policy / "affected_cpus").read_text(encoding="utf-8").split(),
                "governor": (policy / "scaling_governor").read_text(encoding="utf-8").strip(),
                "maximum_khz": int((policy / "scaling_max_freq").read_text(encoding="utf-8")),
            })
        except (OSError, ValueError):
            continue
    return {
        "cpu": next(iter(read_fields("/proc/cpuinfo", r"^(?:model name|Hardware)\s*:\s*(.+)$")), None),
        "logical_cpus": os.cpu_count(),
        "available_cpus": len(os.sched_getaffinity(0)),
        "cpu_frequency_policies": policies,
        "memory_kib": next(map(int, read_fields("/proc/meminfo", r"^MemTotal:\s+(\d+) kB$")), None),
        "cache_mount": mount_for(cache),
        "output_mount": mount_for(output),
        "task_storage_accounting_reported": bool(read_fields("/proc/self/io", r"^read_bytes:\s+(\d+)$")),
    }


def terrain_cache_sizes(status):
    worlds = re.findall(r"^World relief \| ([^|]+?) \| (\d+) B \| (.+)$", status, re.MULTILINE)
    sources = re.search(r"^(\d+) B source cache(?: \||$)", status, re.MULTILINE)
    # Older comparison binaries also report their separate regional products.
    regional = re.search(r"^(\d+) B source cache \| (\d+) prepared relief cache entries \| (\d+) B mesh cache$",
                         status, re.MULTILINE)
    normalized = re.search(r"^Normalized terrain \| (\d+) tiles \| (\d+) B$", status, re.MULTILINE)
    sizes = {
        "world_grids": [dict(tier=tier, bytes=int(size), status=description) for tier, size, description in worlds],
        "regional_source_bytes": int(sources[1]) if sources else None,
        "normalized_tiles": int(normalized[1]) if normalized else None,
        "normalized_bytes": int(normalized[2]) if normalized else None,
    }
    if regional:
        sizes.update(regional_meshes=int(regional[2]), regional_mesh_bytes=int(regional[3]))
    return sizes


def make_summary(results, model, title="Offline worldwide relief benchmark", *, snapshots=True):
    rows = ["| View | Process wall (s) | First draft (ms) | First contribution (ms) | First detail (ms) | "
            "First settled (ms) | CPU p50 (ms) | CPU p95 (ms) | "
            "CPU p99 (ms) | GPU mean (ms) | GPU p50 (ms) | GPU p95 (ms) | GPU p99 (ms) | Mean draws | Mean terrain triangles | Peak geometry (MiB) | Relief uploads (MiB) |",
            "| --- |" + " ---: |" * (5 + len(PROFILE_METRICS))]
    usage_rows = ["| View | Active CPU cores | Peak RSS (MiB) | Managed Vulkan peak (MiB) | Storage read (MiB) | Storage written (MiB) |",
                  "| --- | ---: | ---: | ---: | ---: | ---: |"]
    process_metrics = (("process", "cpu_active_cores", 1), ("process", "peak_rss_kib", 1024),
                       ("managed_memory", "vulkan_peak_kib", 1024),
                       ("process", "storage_read_bytes", 1 << 20), ("process", "storage_write_bytes", 1 << 20))
    for view, samples in results.items():
        wall = median(sample["wall_seconds"] for sample in samples)
        events = []
        for field in ("draft first frame", "regional contribution first frame", "detail first frame",
                      "settled first frame"):
            times = [sample["relief_events_seconds"][field] * 1000 for sample in samples
                     if field in sample["relief_events_seconds"]]
            events.append(f"{median(times):.2f}" if times else "—")
        profiles = []
        for metric in PROFILE_METRICS:
            values = [float(sample["renderer"][metric]) for sample in samples if metric in sample["renderer"]]
            profiles.append(f"{median(values):.2f}" if values else "—")
        rows.append(f"| {view} | {wall:.3f} | " + " | ".join(events + profiles) + " |")
        process_values = []
        for category, metric, divisor in process_metrics:
            values = [sample[category][metric] / divisor for sample in samples if metric in sample[category]]
            process_values.append(f"{median(values):.2f}" if values else "—")
        usage_rows.append(f"| {view} | " + " | ".join(process_values) + " |")
    included = "startup, rendering, snapshot writing and teardown" if snapshots else "startup, rendering and teardown"
    return (
        f"# {title}\n\n"
        f"Device {model or platform.machine()}. Entries are medians of individual runs. "
        "Frame percentiles are calculated per run before taking their median. "
        f"Process wall time includes {included}.\n\n"
        + "\n".join(rows) + "\n\n" + "\n".join(usage_rows) + "\n"
    )


def matched_contact_sheet(output, results, builds):
    from PIL import Image, ImageDraw

    order = tuple(build for build in ("baseline", "reviewed", "reference", "candidate") if build in builds)
    scenarios = [name for name in results["candidate"] if not name.endswith("/cold")]
    tile_width, tile_height = 384, 256
    image = Image.new("RGB", (len(order) * tile_width, len(scenarios) * tile_height + 26), (20, 24, 28))
    draw = ImageDraw.Draw(image)
    earlier_label = "Earlier CDLOD" if "reference" in builds else "Reviewed CDLOD"
    labels = {"baseline": "Pre-PR main", "reviewed": earlier_label, "reference": "Reviewed CDLOD",
              "candidate": "Candidate"}
    for column, build in enumerate(order):
        x = column * tile_width
        draw.text((x + 8, 6), labels[build], fill="white")
        for row, name in enumerate(scenarios):
            y = 26 + row * tile_height
            capture = results[build][name][0]["image"]
            with Image.open(output / capture) as frame:
                frame.thumbnail((tile_width - 2, tile_height - 20), Image.Resampling.LANCZOS)
                image.paste(frame, (x + (tile_width - frame.width) // 2, y))
            draw.text((x + 8, y + tile_height - 19), name.split("/")[0].replace("-", " "), fill="white")
    image.save(output / "matched-replays.jpg", quality=90)


def parse_size(value):
    parsed = re.fullmatch(r"([0-9]+)x([0-9]+)", value)
    if not parsed or any(not 64 <= int(dimension) <= 8192 for dimension in parsed.groups()):
        raise argparse.ArgumentTypeError("use WIDTHxHEIGHT with both dimensions between 64 and 8192")
    return tuple(map(int, parsed.groups()))


def file_sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def seed_source_cache(source, target, *, link_world_inputs=False):
    target.mkdir()
    for name in SOURCE_DIRECTORIES:
        directory = source / name
        if directory.is_dir():
            destination = target / name
            if link_world_inputs and name == "world-relief-v1":
                destination.mkdir()
                for tier in ("coarse", "medium", "full"):
                    grid = directory / f"{tier}.grid"
                    if grid.is_file():
                        (destination / grid.name).symlink_to(grid.resolve())
            else:
                copy_inputs(directory, destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plotter", type=Path)
    parser.add_argument("output", type=Path, help="new output directory")
    parser.add_argument("--cache-dir", type=Path, help="existing candidate cache")
    parser.add_argument("--baseline", type=Path, help="pre-PR binary for matched comparison")
    parser.add_argument("--baseline-cache-dir", type=Path, help="existing pre-PR cache")
    parser.add_argument("--reviewed", type=Path, help="reviewed CDLOD binary for matched comparison")
    parser.add_argument("--reviewed-cache-dir", type=Path, help="existing reviewed CDLOD cache")
    parser.add_argument("--reference", type=Path, help="additional CDLOD binary for matched comparison")
    parser.add_argument("--reference-cache-dir", type=Path, help="existing additional CDLOD cache")
    parser.add_argument("--paired-source-dir", type=Path,
                        help="seed fresh caches with these raw source directories for cold/warm pairs")
    parser.add_argument("--link-world-inputs", action="store_true",
                        help="share offline worldwide grids through symbolic links")
    parser.add_argument("--view", choices=[case.name for case in CASES + MORE_CASES], action="append",
                        help="choose a benchmark viewpoint; repeat to select more")
    parser.add_argument("--all-geographies", action="store_true", help="use the extended geographic suite")
    parser.add_argument("--runs", type=int, default=5, help="repetitions per viewpoint, build and cache state")
    parser.add_argument("--frames", type=int, default=120, help="number of settled frames to present per launch")
    parser.add_argument("--prepare-jobs", type=int, default=2, help="requested chart and terrain preparation workers")
    parser.add_argument("--size", type=parse_size, default=(WIDTH, HEIGHT), help="Vulkan drawable WIDTHxHEIGHT")
    parser.add_argument("--tilt", type=float, default=TILT, help="static capture tilt in degrees")
    parser.add_argument("--rotation", type=float, default=0, help="static capture rotation in degrees")
    parser.add_argument("--cell", action="append", default=[], help="include this NOAA ENC cell in static captures")
    parser.add_argument("--relief-providers", help="set the same terrain provider list on every static capture")
    parser.add_argument("--expect-pi", action="store_true", help="require a physical Raspberry Pi 4 or 5 and V3DV")
    parser.add_argument("--stress", action="store_true", help="also replay an interactive pan, zoom, rotation and tilt burst")
    parser.add_argument("--stress-frames", action="store_true", help="save X11 replay frames and a contact sheet with Pillow")
    parser.add_argument("--stress-budget", type=int, action="append", default=[], metavar="MIB",
                        help="also replay at this CPU and Vulkan budget; repeat to test multiple budgets")
    parser.add_argument("--stress-tours", type=int, default=0, metavar="COUNT",
                        help="make distant round trips in the same process and sample resource retention")
    parser.add_argument("--stress-trace", action="store_true",
                        help="collect per-frame terrain draw coverage from the interactive trace")
    parser.add_argument("--contact-sheet", action="store_true", help="save matched Vulkan frames in a contact sheet with Pillow")
    parser.add_argument("--timing-only", action="store_true", help="measure presentation without writing snapshots")
    parser.add_argument("--verify-hawaii", action="store_true", help="verify island and seabed pixels with Pillow")
    parser.add_argument("--require-detail", action="store_true", help="fail if a static replay never presents regional terrain")
    args = parser.parse_args()
    if not 1 <= args.runs <= 30 or not 1 <= args.frames <= 600:
        parser.error("choose 1–30 runs and 1–600 frames")
    if not 1 <= args.prepare_jobs <= 2_147_483_647:
        parser.error("--prepare-jobs must be a positive signed 32-bit integer")
    if not 0 <= args.tilt <= 85 or not -360 <= args.rotation <= 360:
        parser.error("choose 0–85 degrees tilt and -360–360 degrees rotation")
    comparison_paths = {"baseline": (args.baseline, args.baseline_cache_dir),
                        "reviewed": (args.reviewed, args.reviewed_cache_dir),
                        "reference": (args.reference, args.reference_cache_dir)}
    cache_paths = [args.cache_dir, *(cache for _, cache in comparison_paths.values())]
    if args.paired_source_dir:
        if any(cache_paths):
            parser.error("paired runs create their own caches from --paired-source-dir")
        if not args.paired_source_dir.is_dir():
            parser.error("--paired-source-dir must be an existing directory")
    elif not args.cache_dir or any(bool(binary) != bool(cache) for binary, cache in comparison_paths.values()):
        parser.error("supply --cache-dir and one distinct cache per comparison binary")
    if args.link_world_inputs and not args.paired_source_dir:
        parser.error("--link-world-inputs requires --paired-source-dir")
    if args.stress_frames and not args.stress:
        parser.error("--stress-frames requires --stress")
    if (args.stress_budget or args.stress_tours or args.stress_trace) and not args.stress:
        parser.error("stress budgets, tours and traces require --stress")
    if not 0 <= args.stress_tours <= 100 or any(not 32 <= budget <= 3072 for budget in args.stress_budget):
        parser.error("choose 0–100 stress tours and budgets between 32 and 3072 MiB")
    if args.timing_only and (args.contact_sheet or args.verify_hawaii or args.stress_frames):
        parser.error("snapshot and frame capture options require a separate run from --timing-only")
    if args.verify_hawaii and args.tilt != TILT:
        parser.error("--verify-hawaii uses the default Hawaii camera tilt")
    model = board_model()
    if args.expect_pi and (platform.machine() != "aarch64" or not re.match(r"Raspberry Pi [45]\b", model or "")):
        parser.error("the kernel device tree must identify a Raspberry Pi 4 or 5 running arm64")

    paths = {"candidate": (args.plotter, args.cache_dir), **comparison_paths}
    binaries = {label: binary.resolve(strict=True) for label, (binary, _) in paths.items() if binary is not None}
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    for directory in ("images", "logs"):
        (output / directory).mkdir()
    with tempfile.TemporaryDirectory(dir=output, prefix="trial-caches-") as temporary:
        run_benchmark(args, model, paths, binaries, output, Path(temporary))


def run_benchmark(args, model, paths, binaries, output, temporary):
    source = args.paired_source_dir.resolve() if args.paired_source_dir else None

    def seed_cache(original, target):
        seed_source_cache(original, target, link_world_inputs=args.link_world_inputs)

    if source:
        seed = temporary / "seed"
        seed_cache(source, seed)
        trial_cache = temporary / "cache"
        builds = {label: (binary, trial_cache) for label, binary in binaries.items()}
    else:
        builds = {label: (binary, paths[label][1].resolve(strict=True)) for label, binary in binaries.items()}
        if len({cache for _, cache in builds.values()}) != len(builds):
            raise ValueError("use separate caches to isolate derived terrain products")

    def cache_status(build, phase, directory=None):
        program, cache = builds[build]
        status, _ = run([program, "--offline", "--cache-dir", directory or cache, "--relief-cache-status"],
                        output / f"logs/{build}-cache-status-{phase}.log")
        return status

    def check_device(sample):
        if args.expect_pi and not re.match(r"^(?:Broadcom )?V3D", sample["vulkan_device"] or "", re.I):
            raise RuntimeError("The renderer did not use the Pi's native V3DV hardware device.")

    selected = set(args.view or ())
    if selected:
        cases = tuple(case for case in CASES + MORE_CASES if case.name in selected)
    else:
        cases = CASES + (MORE_CASES if args.all_geographies else ())
    if args.cell and len(cases) != 1:
        raise ValueError("select one benchmark camera for a set of ENC cells")

    states = ("cold", "warm") if source else ("reused",)
    scenarios = [f"{case.name}/{state}" if source else case.name for case in cases for state in states]
    results = {build: {scenario: [] for scenario in scenarios} for build in builds}
    if source:
        seed_cache(seed, trial_cache)
    statuses = {build: cache_status(build, "before") for build in builds}
    if source:
        shutil.rmtree(trial_cache)
    last_statuses = {}
    for repetition in range(args.runs):
        # Rotate the order as well as reversing it so all builds have a turn
        # in every position in the comparison.
        items = tuple(builds.items())
        offset = repetition % len(items)
        ordered = items[offset:] + items[:offset]
        if (repetition // len(items)) % 2:
            ordered = tuple(reversed(ordered))
        for case in cases if repetition % 2 == 0 else reversed(cases):
            for build, (program, directory) in ordered:
                if source:
                    seed_cache(seed, directory)
                for state in states:
                    phase = f"{build}-{state}-{repetition + 1}"
                    sample = capture(program, case, phase, directory, output, frames=args.frames,
                                     measure_resources=True, size=args.size, tilt=args.tilt,
                                     rotation=args.rotation, cells=args.cell, providers=args.relief_providers,
                                     snapshot=not args.timing_only, prepare_jobs=args.prepare_jobs)
                    events = sample["relief_events_seconds"]
                    if "draft first frame" not in events:
                        raise RuntimeError(f"{build} presented no draft terrain for {case.name}")
                    if args.require_detail and "detail first frame" not in events:
                        raise RuntimeError(f"{build} presented no regional detail for {case.name}")
                    if args.verify_hawaii and case.name == "hawaii":
                        verify_hawaii_surface(output / sample["image"])
                    check_device(sample)
                    key = f"{case.name}/{state}" if source else case.name
                    results[build][key].append(sample)
                if source:
                    after = cache_status(build, f"{case.name}-{repetition + 1}")
                    sample["terrain_cache_sizes"] = terrain_cache_sizes(after)
                    last_statuses[build] = after
                    shutil.rmtree(directory)
    stress = {}
    budget_stress = {}
    if args.stress:
        for build, (program, directory) in builds.items():
            if source:
                seed_cache(seed, directory)
            frames = output / f"{build}-replay" if args.stress_frames else None
            prefix = f"{build}-viewport-stress"
            trace_path = output / f"logs/{prefix}.json" if args.stress_trace else None
            stress[build] = stress_viewport(program, cases[0], directory, output / f"logs/{prefix}.log", frames,
                                           measure_resources=True, tours=args.stress_tours, size=args.size,
                                           trace_path=trace_path, prepare_jobs=args.prepare_jobs)
            check_device(stress[build])
            if frames is not None:
                replay_contact_sheet(frames)
            if source:
                shutil.rmtree(directory)
            if args.stress_budget:
                budget_stress[build] = {}
                for budget in sorted(set(args.stress_budget)):
                    if source:
                        seed_source_cache(seed, directory)
                    prefix = f"{build}-viewport-{budget}mib"
                    frames = output / f"{prefix}-replay" if args.stress_frames else None
                    trace_path = output / f"logs/{prefix}.json" if args.stress_trace else None
                    sample = stress_viewport(program, cases[0], directory, output / f"logs/{prefix}.log", frames,
                                             measure_resources=True, budget=(budget, budget), tours=args.stress_tours,
                                             size=args.size, trace_path=trace_path, prepare_jobs=args.prepare_jobs)
                    check_device(sample)
                    budget_stress[build][budget] = sample
                    if frames is not None:
                        replay_contact_sheet(frames)
                    if source:
                        shutil.rmtree(directory)
    if not source:
        last_statuses = {build: cache_status(build, "after") for build in builds}
    sizes = {build: {"before": terrain_cache_sizes(statuses[build]),
                     "after": terrain_cache_sizes(last_statuses[build])} for build in builds}
    display, drivers = graphics_details()
    for scenario_map in results.values():
        for samples in scenario_map.values():
            for sample in samples:
                sample["vulkan_driver"] = drivers.get(sample["vulkan_device"])
    for sample in stress.values():
        sample["vulkan_driver"] = drivers.get(sample["vulkan_device"])
    for budgets in budget_stress.values():
        for sample in budgets.values():
            sample["vulkan_driver"] = drivers.get(sample["vulkan_device"])
    report = {
        "model": model,
        "kernel": platform.release(),
        "architecture": platform.machine(),
        "os": platform.freedesktop_os_release().get("PRETTY_NAME"),
        "host": {build: host_details(directory.parent if source else directory, output)
                 for build, (_, directory) in builds.items()},
        "binaries": {build: {"path": str(program), "sha256": file_sha256(program)}
                     for build, (program, _) in builds.items()},
        "display": display,
        "window": {"width": args.size[0], "height": args.size[1], "tilt_degrees": args.tilt,
                   "rotation_degrees": args.rotation},
        "settled_frames_per_run": args.frames,
        "preparation_workers_requested": args.prepare_jobs,
        "snapshots": not args.timing_only,
        "view_bounds": {case.name: case.view() for case in cases},
        "noaa_cells": args.cell,
        "relief_providers": args.relief_providers,
        "paired_source_dir": str(source) if source else None,
        "linked_world_inputs": args.link_world_inputs,
    }
    if source:
        report["source_files"] = {str(path.relative_to(seed)): path.stat().st_size
                                  for path in sorted(seed.rglob("*")) if path.is_file()}
    for build in builds:
        build_report = {"cache_status": statuses[build].splitlines(),
                        "terrain_cache_sizes": sizes[build], "scenarios": results[build]}
        if args.stress:
            build_report["viewport_stress"] = stress[build]
        if build in budget_stress:
            build_report["viewport_budget_stress"] = budget_stress[build]
        if build == "candidate":
            report.update(build_report)
        else:
            report[build] = build_report
    (output / "metrics.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    earlier_title = "Earlier CDLOD" if "reference" in builds else "Reviewed CDLOD"
    titles = {"candidate": "Offline terrain benchmark", "baseline": "Pre-PR baseline", "reviewed": earlier_title,
              "reference": "Reviewed CDLOD"}
    summary = "\n".join(make_summary(results[build], model, titles[build], snapshots=not args.timing_only)
                        for build in builds)
    if args.contact_sheet:
        matched_contact_sheet(output, results, builds)
        summary += "\n[Matched Vulkan frames](matched-replays.jpg)\n"
    (output / "summary.md").write_text(summary, encoding="utf-8")


if __name__ == "__main__":
    main()
