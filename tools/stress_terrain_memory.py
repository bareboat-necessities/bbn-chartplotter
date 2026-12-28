#!/usr/bin/env python3
"""Replay terrain navigation and sample resource retention on Linux/X11."""

import argparse
import json
import math
import os
from pathlib import Path
import re
import shlex
import shutil
from statistics import median
import subprocess
import time

from viewer_options import viewer_options
from benchmark_world_relief import file_sha256, host_details, parse_size
from render_world_relief import CASES, MORE_CASES, VALIDATION_ERROR, renderer_metrics, wait_with_usage


MANAGED = re.compile(
    r"CPU (\d+)/(\d+), preparation (\d+)/(\d+), Vulkan (\d+)/(\d+).*?"
    r"\| cache (\d+)/(\d+) KiB disk current/peak"
)
RESERVATIONS = re.compile(
    r"Reservations (\d+) pending, (\d+) rejected, (\d+) cancelled \| eviction (\d+) completed"
)
PREPARATION = re.compile(
    r"Preparation (\d+) running, (\d+) waiting for capacity, (\d+)/(\d+) worker limit \| queued( [0-9 ]+)"
)
CHART_VISIBILITY = re.compile(r"\| annotation ranges (\d+)")
REPLAY = (
    ("pan-zoom-rotate-tilt", ("Right", "Right", "Up", "equal", "equal", "q", "w", "w"), True),
    ("relief-exit", ("s", "s", "s", "s"), False),
    ("relief-reentry", ("w", "w"), True),
    *(
        (name, ("Home", "w", "w", *("minus",) * 10, *pan, *("equal",) * 10), True)
        for name, pan in (
            ("west", ("Left",) * 9 + ("Up",)),
            ("east", ("Right",) * 9 + ("Up",)),
            ("southwest", ("Left",) * 5 + ("Down",) * 2),
        )
    ),
    ("home", ("Home", "w", "w"), True),
)


def xdotool(*arguments):
    return subprocess.run(["xdotool", *arguments], text=True, capture_output=True,
                          check=True, timeout=15).stdout.strip()


def resize_window(window, size):
    xdotool("windowsize", "--sync", window, *map(str, size))
    geometry = dict(line.split("=", 1) for line in xdotool("getwindowgeometry", "--shell", window).splitlines())
    actual = int(geometry["WIDTH"]), int(geometry["HEIGHT"])
    if actual != size:
        raise RuntimeError(f"X11 window resized to {actual}, expected {size}")


def proc_values(path, keys):
    try:
        return {
            key: int(values.split()[0])
            for key, _, values in (line.partition(":") for line in path.read_text().splitlines())
            if key in keys
        }
    except OSError:
        return {}


def process_memory(pid):
    proc = Path(f"/proc/{pid}")
    status_keys = {
        "VmRSS": "rss_kib", "RssAnon": "anonymous_kib", "RssFile": "file_backed_kib",
        "RssShmem": "shared_kib", "Threads": "threads",
    }
    rollup_keys = {
        "Rss": "rss_kib", "Anonymous": "anonymous_kib", "Pss": "pss_kib",
        "Pss_Anon": "pss_anonymous_kib", "Pss_File": "pss_file_backed_kib",
        "Pss_Shmem": "pss_shmem_kib", "Private_Clean": "private_clean_kib",
        "Private_Dirty": "private_dirty_kib",
    }
    status = proc_values(proc / "status", status_keys)
    rollup = proc_values(proc / "smaps_rollup", rollup_keys)
    metrics = {status_keys[key]: value for key, value in status.items()}
    # The status counters are approximate. Prefer the page-table walk for
    # the totals and retain the status resident file and shared-memory split.
    metrics.update((rollup_keys[key], value) for key, value in rollup.items())
    if "rss_kib" not in metrics:
        raise RuntimeError(f"Process {pid} disappeared before memory could be sampled")
    metrics["io"] = proc_values(proc / "io", {"read_bytes", "write_bytes", "rchar", "wchar"})
    descriptors = list((proc / "fd").iterdir())
    metrics["file_descriptors"] = len(descriptors)
    metrics["sqlite_file_descriptors"] = 0
    metrics["raster_file_descriptors"] = 0
    driver_clients = {}
    for descriptor in descriptors:
        try:
            target = os.readlink(descriptor).removesuffix(" (deleted)")
        except FileNotFoundError:
            continue
        if re.search(r"\.sqlite3?(?:-(?:wal|shm|journal))?$", target):
            metrics["sqlite_file_descriptors"] += 1
        if Path(target).suffix.lower() in {".grid", ".nc", ".tif", ".tiff", ".kap"}:
            metrics["raster_file_descriptors"] += 1
        if not target.startswith("/dev/dri/"):
            continue
        try:
            info = dict(line.split(":", 1) for line in (proc / "fdinfo" / descriptor.name).read_text().splitlines()
                        if line.startswith("drm-") and ":" in line)
        except OSError:
            continue
        if "drm-client-id" in info:
            client = (info.get("drm-pdev", target), info["drm-client-id"])
            driver_clients[client] = {key: value.strip() for key, value in info.items()}
    if driver_clients:
        metrics["drm_clients"] = list(driver_clients.values())
    return metrics


def cache_sizes(cache):
    databases = {cache / "chart-inventory.sqlite", cache / "features.sqlite",
                 cache / "relief-v1/source-catalog.sqlite3"}
    databases.update(cache.glob("normalized-terrain-v*/*.sqlite3"))
    databases.update(cache.glob("basemap/prepared/*/mesh.sqlite"))
    sizes = {"database_bytes": 0, "wal_bytes": 0}
    for database in databases:
        for field, suffix in (("database_bytes", ""), ("wal_bytes", "-wal")):
            try:
                sizes[field] += database.with_name(database.name + suffix).stat().st_size
            except FileNotFoundError:
                pass
    return sizes


def resource_counts(lines):
    managed = MANAGED.search(lines)
    reservations = RESERVATIONS.search(lines)
    preparation = PREPARATION.search(lines)
    if not (managed and reservations and preparation):
        raise RuntimeError("Missing resource diagnostics from the viewer")
    ledger = ("cpu_kib", "peak_cpu_kib", "preparation_kib", "peak_preparation_kib", "vulkan_kib",
              "peak_vulkan_kib", "observed_disk_kib", "peak_observed_disk_kib")
    resource = dict(zip(ledger, map(int, managed.groups()), strict=True))
    resource.update(zip(("reservations_pending", "reservations_rejected", "reservations_cancelled", "evictions"),
                        map(int, reservations.groups()), strict=True))
    queued = list(map(int, preparation[5].split()))
    resource.update(workers_running=int(preparation[1]), workers_waiting=int(preparation[2]),
                    workers_limit=int(preparation[3]), workers_total=int(preparation[4]),
                    jobs_queued=sum(queued), queue_by_priority=queued)
    return resource


def shutdown_counts(log_text):
    # F9 samples can show zero usage too. Only the report after the final
    # renderer profile is emitted after the canvas and renderer are destroyed.
    _, marker, final = log_text.rpartition("\nProfile: frames=")
    if not marker:
        raise RuntimeError("Missing viewer shutdown profile")
    counts = resource_counts(final)
    results = re.search(r"\| window results (\d+)/\d+ current/peak", final)
    if not results:
        raise RuntimeError("Missing outstanding result count at shutdown")
    counts["queued_results"] = int(results[1])
    return {key: counts[key] for key in ("cpu_kib", "preparation_kib", "vulkan_kib", "reservations_pending",
                                         "workers_running", "workers_waiting", "jobs_queued", "queued_results")}


def parse_checkpoint(lines):
    chart = CHART_VISIBILITY.search(lines)
    runtime = re.search(r"^Terrain runtime \| (.*)$", lines, re.MULTILINE)
    if not (chart and runtime):
        raise RuntimeError("Missing terrain runtime diagnostics from the viewer")
    resource = resource_counts(lines)
    resource["chart_annotation_candidates"] = int(chart[1])
    resource.update((key, int(value)) for key, value in re.findall(r"(\w+)=([0-9]+)", runtime[1]))
    return resource


def checkpoint(log, process):
    deadline = time.monotonic() + 12
    next_request = 0.0
    requests = 0
    lines = []
    while process.poll() is None and time.monotonic() < deadline:
        if requests < 3 and time.monotonic() >= next_request:
            xdotool("key", "F9")
            requests += 1
            next_request = time.monotonic() + 3
        position = log.tell()
        line = log.readline()
        if not line.endswith("\n"):
            log.seek(position)
            time.sleep(0.02)
            continue
        if line.startswith("Native visibility at "):
            lines = []
        lines.append(line)
        if line.startswith("Terrain runtime | "):
            try:
                return {**parse_checkpoint("".join(lines)), "diagnostic_requests": requests}
            except RuntimeError as error:
                # Retry immediately if a background message interrupted the record.
                # The timed retries above also recover an unanswered X11 request.
                if requests == 3:
                    raise RuntimeError(f"Unreadable F9 diagnostics after three requests in {log.name}") from error
                lines.clear()
                next_request = 0.0
    if (status := process.poll()) is not None:
        raise RuntimeError(f"Viewer exited with status {status} while waiting for F9 diagnostics in {log.name}")
    raise RuntimeError(f"Timed out waiting for F9 diagnostics in {log.name}")


def trend(samples):
    if len(samples) < 6:
        return {}
    count = len(samples) // 3
    earlier, later = samples[-2 * count:-count], samples[-count:]
    result = {}
    for section, keys in (
        ("process", ("rss_kib", "anonymous_kib", "pss_kib", "file_backed_kib", "shared_kib",
                     "pss_anonymous_kib", "pss_file_backed_kib", "pss_shmem_kib", "private_clean_kib",
                     "private_dirty_kib", "threads", "file_descriptors", "sqlite_file_descriptors",
                     "raster_file_descriptors")),
        ("managed", ("cpu_kib", "vulkan_kib", "texture_descriptor_sets", "textures", "terrain_textures",
                     "previous_terrain_textures", "retired_textures", "gdal_cache_bytes", "workers_running",
                     "workers_waiting", "workers_limit", "workers_total", "jobs_queued")),
        ("cache", ("database_bytes", "wal_bytes")),
    ):
        for key in keys:
            if any(key not in sample[section] for sample in earlier + later):
                continue
            left = [sample[section][key] for sample in earlier]
            right = [sample[section][key] for sample in later]
            result[key] = {"previous_median": median(left), "late_median": median(right),
                           "late_min": min(right), "late_max": max(right), "delta": median(right) - median(left)}
    return result


def run_session(args, case, number, samples, run_start):
    logfile = args.output / f"viewer-{number:02}.log"
    view = f"--view={args.bounds}" if args.bounds else case.view_argument()
    command = [args.plotter, *viewer_options(args.plotter), "--offline", "--cache-dir", args.cache_dir, view,
               "--size", f"{args.size[0]}x{args.size[1]}", "--tilt", "55", "--profile",
               "--msaa", str(args.msaa), "--prefetch-nm", "50", "--prepare-jobs", str(args.workers),
               "--managed-cpu-mib", str(args.cpu_mib), "--gpu-memory-mib", str(args.gpu_mib),
               "--prepare-memory-mib", str(args.prepare_mib),
               "--chart-cache-mib", "16", "--gpu-cache-mib", "16",
               "--disk-cache-mib", str(args.disk_mib)]
    command += [item for provider in args.chart_provider for item in ("--chart-provider", provider)]
    command += [item for cell in args.cell for item in ("--cell", cell)]
    if not args.chart_provider and not args.cell:
        command += ["--basemap-only"]
    if args.relief_providers:
        command += ["--relief-providers", args.relief_providers]

    resize_sizes = {"resize": args.resize_to, "restore-size": args.size} if args.resize_to else {}
    resize_steps = tuple((phase, (), True) for phase in resize_sizes)
    replay = (*REPLAY[:3], *resize_steps, *REPLAY[3:])
    # Keep a streamed log reader; its cursor never scans the entire growing file.
    home, zero_draws, replacements = [], [], []
    tour = 0
    sampled_active = 0
    installer = None
    with logfile.open("w") as log, logfile.open() as reader:
        print(shlex.join(map(str, command)), file=log, flush=True)
        started = time.monotonic()
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
        try:
            window = xdotool("search", "--sync", "--limit", "1", "--onlyvisible", "--all",
                             "--pid", str(process.pid), "--name", "^BBN Chartplotter")
            xdotool("windowfocus", "--sync", window)
            if args.cell:
                # Start the navigation clock after the explicitly requested chart
                # fixture is active at the standard home camera. Otherwise the
                # first move can cancel its load.
                chart = checkpoint(reader, process)
                chart_deadline = time.monotonic() + 60
                while chart["chart_annotation_candidates"] == 0:
                    if re.search(r"^Ready with [1-9]\d* ENC cell\(s\)",
                                 logfile.read_text(errors="replace"), re.MULTILINE):
                        break
                    if process.poll() is not None or time.monotonic() >= chart_deadline:
                        raise RuntimeError(f"Requested NOAA cells did not activate at the home camera: {logfile}")
                    time.sleep(0.25)
                    chart = checkpoint(reader, process)
            xdotool("key", "--delay", "12", "Home", "w", "w")
            # F9 confirms the event loop and Vulkan drawable are live.
            initial = checkpoint(reader, process)
            if args.require_terrain_coverage:
                terrain_deadline = time.monotonic() + 20
                while not initial["active"] or not initial["draws"]:
                    if time.monotonic() >= terrain_deadline:
                        raise RuntimeError(f"Viewer did not present initial terrain: {logfile}")
                    time.sleep(0.05)
                    initial = checkpoint(reader, process)
            ready = time.monotonic()
            deadline = ready + args.duration
            sample_at = ready
            replace_at = ready + args.refresh_every
            while time.monotonic() < deadline:
                sample_tour = time.monotonic() >= sample_at
                if sample_tour:
                    sample_at = time.monotonic() + args.sample_every
                if installer is not None and (code := installer.poll()) is not None:
                    if code != 0:
                        raise RuntimeError(f"Worldwide replacement failed in {replacements[-1]['log']}")
                    replacements[-1]["completed_seconds"] = time.monotonic() - run_start
                    installer = None
                if args.replacement_grid and installer is None and time.monotonic() >= replace_at:
                    grid = args.replacement_grid[len(replacements) % len(args.replacement_grid)]
                    replacement_log = args.output / f"viewer-{number:02}-replacement-{len(replacements) + 1:03}.log"
                    install = [args.plotter, "--offline", "--cache-dir", args.cache_dir,
                               "--relief-resolution", args.replacement_tier, "--import-relief-world", grid]
                    with replacement_log.open("w") as replacement_stream:
                        print(shlex.join(map(str, install)), file=replacement_stream, flush=True)
                        installer = subprocess.Popen(install, stdout=replacement_stream, stderr=subprocess.STDOUT)
                    replacements.append({"started_seconds": time.monotonic() - run_start, "source": str(grid),
                                         "log": str(replacement_log)})
                    replace_at = time.monotonic() + args.refresh_every
                tour += 1
                for phase, keys, active in replay:
                    if phase in resize_sizes:
                        resize_window(window, resize_sizes[phase])
                    else:
                        xdotool("key", "--delay", "12", *keys)
                    time.sleep(args.step_seconds)
                    if not sample_tour:
                        continue
                    managed = checkpoint(reader, process)
                    if bool(managed["active"]) != active:
                        raise RuntimeError(f"Unexpected relief mode during {phase} in {logfile}")
                    sample = {"session": number, "tour": tour, "phase": phase,
                              "seconds": time.monotonic() - run_start,
                              "size": resize_sizes.get(phase, args.size),
                              "window_title": xdotool("getwindowname", window),
                              "managed": managed, "process": process_memory(process.pid),
                              "cache": cache_sizes(args.cache_dir)}
                    print(json.dumps(sample), file=samples, flush=True)
                    if active:
                        sampled_active += 1
                        if not managed["draws"]:
                            zero_draws.append({"tour": tour, "phase": phase})
                    if phase == "home":
                        home.append(sample)
                        print(f"Session {number}, tour {tour}, {sample['seconds']:.1f} s, "
                              f"home RSS {sample['process']['rss_kib'] / 1024:.1f} MiB", flush=True)
                if (status := process.poll()) is not None:
                    raise RuntimeError(f"Viewer exited with status {status} during navigation: {logfile}")
            if installer is not None:
                if installer.wait(timeout=120) != 0:
                    raise RuntimeError(f"Worldwide replacement failed in {replacements[-1]['log']}")
                replacements[-1]["completed_seconds"] = time.monotonic() - run_start
            closing = time.monotonic()
            xdotool("key", "Escape")
            usage = wait_with_usage(process, started, 15)
            close_seconds = time.monotonic() - closing
            if process.returncode != 0:
                raise RuntimeError(f"Viewer exited with status {process.returncode} at shutdown: {logfile}")
        finally:
            for child in (installer, process):
                if child is not None and child.poll() is None:
                    child.kill()
                    child.wait()
    log_text = logfile.read_text(errors="replace")
    if VALIDATION_ERROR.search(log_text) or "Profile: frames=" not in log_text:
        raise RuntimeError(f"Vulkan validation, sanitizer or viewer profile failed: {logfile}")
    return {**renderer_metrics(log_text), "process": usage, "navigation_seconds": closing - ready,
            "close_seconds": close_seconds, "shutdown": shutdown_counts(log_text),
            "tours": tour, "home_samples": len(home),
            "home_trend": trend(home), "sampled_active_frames": sampled_active,
            "sampled_active_zero_draws": zero_draws, "source_replacements": replacements}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plotter", type=Path)
    parser.add_argument("output", type=Path, help="new output directory")
    parser.add_argument("--cache-dir", required=True, type=Path, help="writable, dedicated cache")
    cases = {case.name: case for case in CASES + MORE_CASES}
    parser.add_argument("--view", choices=cases, default="hawaii")
    parser.add_argument("--bounds", help="override the home camera with WEST,SOUTH,EAST,NORTH")
    parser.add_argument("--size", type=parse_size, default=(1280, 720))
    parser.add_argument("--resize-to", type=parse_size, help="alternate X11 window size within every tour")
    parser.add_argument("--duration", type=int, default=1800, help="navigation seconds per session")
    parser.add_argument("--sessions", type=int, default=1, help="number of consecutive viewer lifetimes")
    parser.add_argument("--sample-every", type=float, default=15, help="seconds between instrumented tours")
    parser.add_argument("--step-seconds", type=float, default=0.25, help="pause after each input step")
    parser.add_argument("--cpu-mib", type=int, default=32)
    parser.add_argument("--gpu-mib", type=int, default=32)
    parser.add_argument("--prepare-mib", type=int, help="preparation reservation within the managed CPU budget")
    parser.add_argument("--disk-mib", type=int, default=2048)
    parser.add_argument("--workers", type=int, default=2)
    parser.add_argument("--msaa", type=int, choices=(1, 2, 4), default=1)
    parser.add_argument("--chart-provider", action="append", default=[])
    parser.add_argument("--cell", action="append", default=[], help="include this cached NOAA ENC cell")
    parser.add_argument("--relief-providers")
    parser.add_argument("--replacement-grid", type=Path, action="append", default=[])
    parser.add_argument("--replacement-tier", choices=("medium", "full"), default="medium")
    parser.add_argument("--refresh-every", type=int, default=300, help="seconds between grid replacements")
    parser.add_argument("--require-terrain-coverage", action="store_true",
                        help="fail if a sampled relief-active frame draws no terrain")
    args = parser.parse_args()
    if not os.environ.get("DISPLAY") or shutil.which("xdotool") is None:
        parser.error("a dedicated X11 display and xdotool are required")
    if (not all(map(math.isfinite, (args.sample_every, args.step_seconds)))
            or min(args.duration, args.sessions, args.sample_every, args.step_seconds, args.refresh_every, args.workers) <= 0
            or min(args.cpu_mib, args.gpu_mib) < 32 or args.disk_mib < 64):
        parser.error("times and counts must be positive, CPU/GPU budgets at least 32 MiB, and disk at least 64 MiB")
    if args.prepare_mib is None:
        args.prepare_mib = min(32, args.cpu_mib // 4)
    if not 0 < args.prepare_mib < args.cpu_mib:
        parser.error("the preparation allocation must fit inside the managed CPU budget with room for charts")
    if args.resize_to == args.size:
        parser.error("--resize-to must use a different size from --size")
    if not args.plotter.is_file() or any(not path.is_file() for path in args.replacement_grid):
        parser.error("the executable and each replacement grid must exist")
    if os.environ.get("CHART_API_TERRAIN_TRACE") or os.environ.get("CHART_API_TERRAIN_FRAME_CAPTURE"):
        parser.error("unset CHART_API_TERRAIN_TRACE and CHART_API_TERRAIN_FRAME_CAPTURE before a memory run")
    args.plotter = args.plotter.resolve()
    args.cache_dir = args.cache_dir.resolve()
    args.cache_dir.mkdir(parents=True, exist_ok=True)
    args.output.mkdir(parents=True, exist_ok=False)
    started = time.monotonic()
    report = {"size": args.size, "resize_to": args.resize_to, "view": args.view, "duration_seconds": args.duration,
              "bounds": args.bounds or cases[args.view].view(),
              "budget_cpu_mib": args.cpu_mib, "budget_gpu_mib": args.gpu_mib, "budget_disk_mib": args.disk_mib,
              "budget_preparation_mib": args.prepare_mib,
              "workers": args.workers, "msaa": args.msaa, "sample_every_seconds": args.sample_every,
              "binary_sha256": file_sha256(args.plotter), "host": host_details(args.cache_dir, args.output),
              "sessions": []}
    with (args.output / "samples.jsonl").open("w") as samples:
        for number in range(1, args.sessions + 1):
            report["sessions"].append(run_session(args, cases[args.view], number, samples, started))
    (args.output / "metrics.json").write_text(json.dumps(report, indent=2) + "\n")
    if any(any(run["shutdown"].values()) for run in report["sessions"]):
        parser.exit(1, "Outstanding managed resources or work at shutdown. See metrics.json.\n")
    if args.require_terrain_coverage and any(run["sampled_active_zero_draws"] for run in report["sessions"]):
        parser.exit(1, "At least one sampled relief-active frame drew no terrain. See metrics.json.\n")


if __name__ == "__main__":
    main()
