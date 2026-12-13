#!/usr/bin/env python3
"""Measure repeated offline terrain rendering on the device running this tool."""

import argparse
import json
import os
from pathlib import Path
import platform
import re
from statistics import median
import subprocess

from render_world_relief import (
    CASES, MORE_CASES, HEIGHT, TILT, WIDTH, capture, replay_contact_sheet, run, stress_viewport,
    verify_hawaii_surface,
)


PROFILE_METRICS = (
    "cpu_p50_ms",
    "cpu_p95_ms",
    "cpu_p99_ms",
    "gpu_render_ms",
    "gpu_p95_ms",
    "avg_draws",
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


def make_summary(results, model, title="Offline worldwide relief benchmark"):
    rows = ["| View | Process wall (s) | First draft (ms) | First detail (ms) | CPU p50 (ms) | CPU p95 (ms) | "
            "CPU p99 (ms) | GPU mean (ms) | GPU p95 (ms) | Mean draws | Peak geometry (MiB) | Relief uploads (MiB) |",
            "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
    usage_rows = ["| View | Active CPU cores | Peak RSS (MiB) | Managed Vulkan peak (MiB) | Storage read (MiB) | Storage written (MiB) |",
                  "| --- | ---: | ---: | ---: | ---: | ---: |"]
    process_metrics = (("process", "cpu_active_cores", 1), ("process", "peak_rss_kib", 1024),
                       ("managed_memory", "vulkan_peak_kib", 1024),
                       ("process", "storage_read_bytes", 1 << 20), ("process", "storage_write_bytes", 1 << 20))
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
        process_values = []
        for category, metric, divisor in process_metrics:
            values = [sample[category][metric] / divisor for sample in samples if metric in sample[category]]
            process_values.append(f"{median(values):.2f}" if values else "—")
        usage_rows.append(f"| {view} | " + " | ".join(process_values) + " |")
    return (
        f"# {title}\n\n"
        f"Device {model or platform.machine()}. Entries are medians of individual runs. "
        "Frame percentiles are calculated per run before taking their median. "
        "Process wall time includes application startup, snapshot writing and teardown.\n\n"
        + "\n".join(rows) + "\n\n" + "\n".join(usage_rows) + "\n"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plotter", type=Path)
    parser.add_argument("output", type=Path, help="new output directory")
    parser.add_argument("--cache-dir", required=True, type=Path, help="candidate cache")
    parser.add_argument("--baseline", type=Path, help="baseline binary to compare under the same cameras")
    parser.add_argument("--baseline-cache-dir", type=Path, help="separate baseline cache seeded with identical sources")
    parser.add_argument("--view", choices=[case.name for case in CASES + MORE_CASES], action="append",
                        help="choose a benchmark viewpoint; repeat to select more")
    parser.add_argument("--all-geographies", action="store_true", help="use the extended geographic suite")
    parser.add_argument("--runs", type=int, default=5, help="independent process launches per view")
    parser.add_argument("--frames", type=int, default=120, help="number of settled frames to present per launch")
    parser.add_argument("--expect-pi", action="store_true", help="require a physical Raspberry Pi 4 or 5 and V3DV")
    parser.add_argument("--stress", action="store_true", help="also replay an interactive pan, zoom, rotation and tilt burst")
    parser.add_argument("--stress-frames", action="store_true", help="save X11 replay frames and a contact sheet with Pillow")
    parser.add_argument("--verify-hawaii", action="store_true", help="verify island and seabed pixels with Pillow")
    args = parser.parse_args()
    if not 1 <= args.runs <= 30 or not 1 <= args.frames <= 600:
        parser.error("choose 1–30 runs and 1–600 frames")
    if (args.baseline is None) != (args.baseline_cache_dir is None):
        parser.error("provide --baseline and --baseline-cache-dir together")
    if args.stress_frames and not args.stress:
        parser.error("--stress-frames requires --stress")
    model = board_model()
    if args.expect_pi and (platform.machine() != "aarch64" or not re.match(r"Raspberry Pi [45]\b", model or "")):
        parser.error("the kernel device tree must identify a Raspberry Pi 4 or 5 running arm64")

    binary = args.plotter.resolve(strict=True)
    cache = args.cache_dir.resolve(strict=True)
    builds = {"candidate": (binary, cache)}
    if args.baseline:
        baseline_cache = args.baseline_cache_dir.resolve(strict=True)
        if baseline_cache == cache:
            parser.error("use separate caches to isolate derived terrain products")
        builds["baseline"] = (args.baseline.resolve(strict=True), baseline_cache)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    for directory in ("images", "logs"):
        (output / directory).mkdir()
    def cache_status(build, phase):
        program, directory = builds[build]
        status, _ = run([program, "--offline", "--cache-dir", directory, "--relief-cache-status"],
                        output / f"logs/{build}-cache-status-{phase}.log")
        return status

    def check_device(sample):
        if args.expect_pi and not re.match(r"^(?:Broadcom )?V3D", sample["vulkan_device"] or "", re.I):
            raise RuntimeError("The renderer did not use the Pi's native V3DV hardware device.")

    statuses = {build: cache_status(build, "before") for build in builds}
    selected = set(args.view or ())
    if selected:
        cases = tuple(case for case in CASES + MORE_CASES if case.name in selected)
    else:
        cases = CASES + (MORE_CASES if args.all_geographies else ())
    results = {build: {case.name: [] for case in cases} for build in builds}
    for repetition in range(args.runs):
        ordered = tuple(builds.items())
        if repetition % 2:
            ordered = tuple(reversed(ordered))
        for case in cases if repetition % 2 == 0 else reversed(cases):
            for build, (program, directory) in ordered:
                sample = capture(program, case, f"{build}-benchmark-{repetition + 1}", directory, output,
                                 frames=args.frames, measure_resources=True)
                if "draft first frame" not in sample["relief_events_seconds"]:
                    raise RuntimeError(f"{build} presented no draft terrain for {case.name}")
                if args.verify_hawaii and case.name == "hawaii":
                    verify_hawaii_surface(output / sample["image"])
                check_device(sample)
                results[build][case.name].append(sample)
    stress = {}
    if args.stress:
        for build, (program, directory) in builds.items():
            frames = output / f"{build}-replay" if args.stress_frames else None
            stress[build] = stress_viewport(program, cases[0], directory, output / f"logs/{build}-viewport-stress.log",
                                           frames, measure_resources=True)
            check_device(stress[build])
            if frames is not None:
                replay_contact_sheet(frames)
    sizes = {build: {"before": terrain_cache_sizes(statuses[build]),
                     "after": terrain_cache_sizes(cache_status(build, "after"))} for build in builds}
    display, drivers = graphics_details()
    for scenarios in results.values():
        for samples in scenarios.values():
            for sample in samples:
                sample["vulkan_driver"] = drivers.get(sample["vulkan_device"])
    for sample in stress.values():
        sample["vulkan_driver"] = drivers.get(sample["vulkan_device"])
    report = {
        "model": model,
        "kernel": platform.release(),
        "architecture": platform.machine(),
        "os": platform.freedesktop_os_release().get("PRETTY_NAME"),
        "host": {build: host_details(directory, output) for build, (_, directory) in builds.items()},
        "display": display,
        "window": {"width": WIDTH, "height": HEIGHT, "tilt_degrees": TILT},
        "settled_frames_per_run": args.frames,
        "cache_status": statuses["candidate"].splitlines(),
        "terrain_cache_sizes": sizes["candidate"],
        "view_bounds": {case.name: case.view() for case in cases},
        "scenarios": results["candidate"],
    }
    if args.stress:
        report["viewport_stress"] = stress["candidate"]
    if args.baseline:
        report["baseline"] = {"cache_status": statuses["baseline"].splitlines(),
                              "terrain_cache_sizes": sizes["baseline"], "scenarios": results["baseline"]}
        if args.stress:
            report["baseline"]["viewport_stress"] = stress["baseline"]
    (output / "metrics.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    summary = make_summary(results["candidate"], model)
    if args.baseline:
        summary += "\n" + make_summary(results["baseline"], model, "Baseline")
    (output / "summary.md").write_text(summary, encoding="utf-8")


if __name__ == "__main__":
    main()
