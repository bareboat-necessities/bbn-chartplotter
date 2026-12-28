#!/usr/bin/env python3
"""Capture BBN basemap cases and report reproducible preparation and frame measurements."""

import argparse
from dataclasses import asdict, dataclass
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import statistics
import subprocess
import tempfile
import time

from PIL import Image, ImageChops, ImageDraw


SIZE = (1200, 800)
MERCATOR_RADIUS = 6378137.0
REVISION = "https://raw.githubusercontent.com/chartcatalogs/catalogs/master/OSMSHP_Catalog.xml"
OSM_CREDIT = "© OpenStreetMap contributors · ODbL · openstreetmap.org/copyright"
LEVELS = ("low", "medium", "high", "full")
VALIDATION_PATTERN = re.compile(r"Validation Error|VUID-\S+|SYNC-HAZARD")
RUNTIME_PATTERN = re.compile(r"^Basemap runtime \| resolution ([a-z-]+)", re.M | re.I)
EXTENT_PATTERN = re.compile(r"^Snapshot EPSG:3857 extent ([\d.,+eE-]+)$", re.M)
FRAME_PATTERN = re.compile(r"^Profile: (.+)$", re.M)
OPENCPN_READY = re.compile(r"OpenCPN Initialized in")
OPENCPN_MERCATOR_FACTOR = 0.9996
CHART_API_DAY_LAND = (224, 210, 173)
CHART_API_DAY_WATER = (147, 181, 204)
OPENCPN_DAY_LAND = (170, 175, 80)
OPENCPN_DAY_WATER = (170, 195, 240)


@dataclass(frozen=True)
class View:
    id: str
    title: str
    longitude: float
    latitude: float
    denominator: int
    level: str
    palette: str = "day"
    rotation: int = 0
    tilt: int = 0
    chart: tuple[str, ...] = ()
    minimum_charts: int = 0
    chart_kind: str = "ENC cell"
    relief: bool = False
    ocean: bool = False
    opencpn: bool = False

    def bounds(self):
        # Input extents have the target pixel aspect ratio in EPSG:3857.
        # Scale uses the application's ground distance and 0.28 mm display pixel.
        metres_per_px = self.denominator * 0.00028 / math.cos(math.radians(self.latitude))
        x = math.radians(self.longitude) * MERCATOR_RADIUS
        y = math.asinh(math.tan(math.radians(self.latitude))) * MERCATOR_RADIUS
        half_width, half_height = (metres_per_px * dimension / 2 for dimension in SIZE)
        west = max(-180.0, math.degrees((x - half_width) / MERCATOR_RADIUS))
        east = min(180.0, math.degrees((x + half_width) / MERCATOR_RADIUS))
        if self.id.startswith("antimeridian"):
            west = math.remainder(math.degrees((x - half_width) / MERCATOR_RADIUS), 360)
            east = math.remainder(math.degrees((x + half_width) / MERCATOR_RADIUS), 360)
        south = math.degrees(math.atan(math.sinh((y - half_height) / MERCATOR_RADIUS)))
        north = math.degrees(math.atan(math.sinh((y + half_height) / MERCATOR_RADIUS)))
        return f"{west:.12g},{south:.12g},{east:.12g},{north:.12g}"

    def flags(self):
        return ["--view", self.bounds(), "--size", f"{SIZE[0]}x{SIZE[1]}",
                "--rotation", str(self.rotation), "--tilt", str(self.tilt),
                "--palette", self.palette, "--prefetch-nm", "0"]


BASEMAP_VIEWS = (
    View("worldwide", "Worldwide overview", 0, 0, 111_000_000, "low", opencpn=True),
    View("open-atlantic", "Open Atlantic Ocean", -42, 29, 6_000_000, "medium", ocean=True),
    View("new-york", "New York Harbor", -74.045, 40.612, 115_000, "high", opencpn=True),
    View("helsinki", "Helsinki coast", 25, 60.125, 580_000, "high", opencpn=True),
    View("helsinki-dusk", "Helsinki coast at dusk", 25, 60.125, 580_000, "high", palette="dusk"),
    View("helsinki-night", "Helsinki coast at night", 25, 60.125, 580_000, "high", palette="night"),
    View("stockholm", "Stockholm archipelago", 18.761, 59.405, 185_000, "high", opencpn=True),
    View("amsterdam-ijmuiden", "Amsterdam and IJmuiden", 4.69, 52.457, 660_000, "high", opencpn=True),
    View("north-sea", "North Sea coast", 4.1, 53.2, 7_200_000, "medium", opencpn=True),
    View("venice", "Venice Lido coast", 12.386, 45.419, 7_500, "full", opencpn=True),
    View("melbourne", "Melbourne and Port Phillip Bay", 144.895, -37.975, 187_000, "high", opencpn=True),
    View("melbourne-tilted", "Port Phillip Bay rotated and tilted", 144.895, -37.975, 165_000, "high",
         rotation=32, tilt=44),
    View("antimeridian-fiji", "Antimeridian at Fiji", 179.95, -16.84, 560_000, "high"),
    View("antimeridian-fiji-rotated", "Antimeridian at Fiji, rotated", 179.95, -16.84, 560_000, "high",
         rotation=30, tilt=32),
)

OFFICIAL_VIEWS = (
    View("new-york-enc", "New York Harbor NOAA ENC overlap", -74.045, 40.612, 115_000, "high",
         chart=("--chart-provider", "noaa", "--cell", "US5NYCBG"), minimum_charts=1),
    View("allegheny-inland", "Allegheny River official inland ENC overlap", -79.842, 40.5335, 45_000, "full",
         chart=("--chart-provider", "usace", "--area"), minimum_charts=1),
    View("callao-raster", "Callao Harbor official raster overlap", -77.148, -12.052, 45_000, "full",
         chart=("--chart-provider", "peru", "--chart-cell", "peru:2235"), minimum_charts=1,
         chart_kind="raster chart"),
    View("new-york-relief", "New York Harbor ENC and relief", -74.045, 40.612, 88_000, "high",
         rotation=18, tilt=70, relief=True, chart=("--chart-provider", "noaa", "--cell", "US5NYCBG"),
         minimum_charts=1),
)


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(command, path, timeout=900):
    command = [str(item) for item in command]
    start = time.monotonic()
    with path.open("w", encoding="utf-8") as log:
        print(shlex.join(command), file=log, flush=True)
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=timeout, check=False)
    elapsed = time.monotonic() - start
    log = path.read_text(encoding="utf-8", errors="replace")
    if result.returncode or VALIDATION_PATTERN.search(log):
        raise RuntimeError(f"Failure in {path.name}, status {result.returncode}\n{log[-5000:]}")
    return log, elapsed


def expected_level(desired, available):
    for level in reversed(LEVELS[:LEVELS.index(desired) + 1]):
        if level in available:
            return level
    return "natural-earth"


def runtime_report(log, expected, disabled=False):
    matches = list(RUNTIME_PATTERN.finditer(log))
    if disabled and not matches:
        # A disabled basemap need not instantiate or report a runtime.
        return []
    resolution = matches[-1][1].lower() if matches else "missing"
    if resolution != expected:
        raise RuntimeError(f"Expected active {expected} basemap, got {resolution}\n{log[-5000:]}")
    return [line for line in log.splitlines() if line.startswith("Basemap runtime |")]


def cache_files(path):
    return {str(item.relative_to(path)): [item.stat().st_size, item.stat().st_mtime_ns]
            for item in sorted(path.rglob("*")) if item.is_file()}


def profile_result(log):
    match = FRAME_PATTERN.search(log)
    return ({key: float(value) for key, value in
             re.findall(r"([a-z_\d]+)=([\d.]+(?:e[+-]?\d+)?)", match[1])} if match else {})


def snapshot(viewer, cache, output, view, available, *, stamp=None, online=False, disable=False):
    name = stamp or view.id
    target = output / "images" / f"{name}.png"
    command = [*viewer, "--cache-dir", cache, "--profile", "--snapshot", target, *view.flags()]
    if not online:
        command += ["--offline"]
    if not view.relief:
        command += ["--no-relief"]
    if not view.chart:
        command += ["--basemap-only"]
    if disable:
        command += ["--no-basemap"]
    if view.chart:
        command += [*view.chart]
        if view.chart[-1] == "--area":
            command += [view.bounds()]
    if view.relief:
        command += ["--frames", "3"]
    log, elapsed = run(command, output / "logs" / f"{name}.log")
    if view.minimum_charts:
        charts = re.search(rf"^Ready with (\d+) {re.escape(view.chart_kind)}\(s\)", log, re.M)
        if charts is None or int(charts[1]) < view.minimum_charts:
            raise RuntimeError(f"No expected {view.chart_kind} in {name}\n{log[-5000:]}")
    active = expected_level(view.level, available)
    profile = profile_result(log)
    if view.relief and not profile.get("relief_uploads"):
        raise RuntimeError(f"No terrain geometry was uploaded for {name}\n{log[-5000:]}")
    extent = EXTENT_PATTERN.search(log)
    if not extent or "Saved Vulkan snapshot" not in log:
        raise RuntimeError(f"Missing snapshot or viewport extent in {name}")
    with Image.open(target) as frame:
        if frame.format != "PNG" or frame.size != SIZE:
            raise RuntimeError(f"Unexpected image dimensions or format in {target}")
        # The attribution overlay occupies the bottom edge on basemap-only views.
        extrema = frame.convert("RGB").crop((0, 0, SIZE[0], SIZE[1] - 48)).getextrema()
        uniform = all(lo == hi for lo, hi in extrema)
        if active == view.level and not view.ocean and uniform:
            raise RuntimeError(f"Unexpected uniform coastal image in {target}")
        if view.ocean:
            if not uniform:
                raise RuntimeError(f"Open ocean must be uniform away from the attribution in {target}")
            if active != "natural-earth" and tuple(lo for lo, _ in extrema) != CHART_API_DAY_WATER:
                raise RuntimeError(f"Open ocean must use the unknown-depth basemap water color in {target}")
    return {
        **asdict(view), "id": name, "input_extent_lonlat": view.bounds(), "image_size": SIZE,
        "extent_epsg_3857": [float(value) for value in extent[1].split(",")],
        "active_resolution": active, "offline": not online,
        "observed_runtime": runtime_report(log, active, disabled=disable),
        "frame_profile": profile, "process_wall_seconds": elapsed,
        "image": str(target.relative_to(output)), "image_sha256": sha256(target),
    }


def preparation_benchmark(viewer, cache, output, jobs):
    source = cache / "basemap"
    output_path = output / "logs"
    with tempfile.TemporaryDirectory(prefix="chart_api-basemap-cold-", dir=cache.parent) as work:
        working_cache = Path(work)
        (working_cache / "basemap").mkdir()
        shutil.copy2(source / "manifest.json", working_cache / "basemap")
        # The copied source snapshot is private and immutable from the tester's
        # perspective. Reflinks spare storage when the filesystem supports them.
        subprocess.run(["cp", "-a", "--reflink=auto", "--", source / "sources", working_cache / "basemap"],
                       check=True)
        prep = [*viewer, "--cache-dir", working_cache, "--offline", "--prepare-basemap",
                "--prepare-jobs", jobs, "--profile"]
        cold, cold_elapsed = run(prep, output_path / "prepare-cold.log", timeout=7200)
        snapshot_files = cache_files(working_cache / "basemap" / "prepared")
        if not snapshot_files:
            raise RuntimeError("Cold preparation did not publish basemap mesh files")
        warm = []
        for n in range(1, 4):
            _, elapsed = run(prep, output_path / f"prepare-warm-{n}.log")
            warm.append(elapsed)
            if snapshot_files != cache_files(working_cache / "basemap" / "prepared"):
                raise RuntimeError("Warm preparation changed the prepared mesh files")
    return {
        "cold_prepared_wall_seconds": cold_elapsed, "warm_wall_seconds": warm,
        "warm_median_wall_seconds": statistics.median(warm),
        "prepared_mesh_bytes": sum(item[0] for item in snapshot_files.values()),
        "same_prepared_paths_sizes_and_mtimes": True, "workers_requested": jobs,
        "cold_preparation_diagnostics": [line for line in cold.splitlines() if "basemap" in line.lower()][:100],
        "definition": "Cold preparation starts without prepared meshes. OS page cache is left intact.",
    }


def frame_benchmark(viewer, cache, output, available, frames, repetitions):
    view = next(view for view in BASEMAP_VIEWS if view.id == "helsinki")
    record = {"enabled": [], "disabled": []}
    for repetition in range(repetitions):
        order = ("enabled", "disabled") if repetition % 2 == 0 else ("disabled", "enabled")
        for mode in order:
            command = [*viewer, "--cache-dir", cache, "--offline", "--basemap-only", "--no-relief",
                       "--profile", "--frames", frames, *view.flags()]
            if mode == "disabled":
                command += ["--no-basemap"]
            log, elapsed = run(command, output / "logs" / f"frames-{mode}-{repetition + 1}.log")
            stats = profile_result(log)
            if stats.get("frames", 0) < frames:
                raise RuntimeError(f"Frame profiling failed for {mode}")
            record[mode].append({
                "frame_profile": stats, "process_wall_seconds": elapsed,
                "runtime": runtime_report(log, expected_level(view.level, available) if mode == "enabled"
                                          else "natural-earth", disabled=mode == "disabled"),
            })
    return {
        "view": view.id, "frames_per_run": frames, "results": record,
        "increment_enabled_minus_disabled_ms": {
            metric: statistics.median(item["frame_profile"][metric] for item in record["enabled"])
            - statistics.median(item["frame_profile"][metric] for item in record["disabled"])
            for metric in ("cpu_ms", "cpu_p95_ms", "gpu_render_ms", "gpu_p95_ms")
            if all(metric in item["frame_profile"] for values in record.values() for item in values)
        },
    }


def shape_input(cache, level):
    root = cache / "basemap"
    manifest = json.loads((root / "manifest.json").read_text(encoding="utf-8"))
    entry = next((entry for entry in manifest["sources"] if entry["resolution"] == level), None)
    if entry is None:
        raise RuntimeError(f"No installed OpenCPN source family for {level}")
    directory = root / "sources" / entry["version"] / level / entry["fingerprint"]
    files = []
    checksums = {}
    for item in entry["files"]:
        path = directory / (entry["stem"] + item["extension"])
        if not path.is_file() or path.stat().st_size != item["size"]:
            raise RuntimeError(f"Reference source file does not match installed metadata: {path}")
        files.append(path)
        checksums[path.name] = item["sha256"]
    return files, checksums


def wait_for_window(application, version, log_file):
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        if application.poll() is not None:
            raise RuntimeError("OpenCPN exited before drawing its reference")
        if log_file.exists() and OPENCPN_READY.search(log_file.read_text(encoding="utf-8", errors="replace")):
            windows = subprocess.run(["xdotool", "search", "--onlyvisible", "--name",
                                      "^OpenCPN " + re.escape(version)], capture_output=True, text=True, timeout=5)
            if windows.returncode == 0 and windows.stdout.strip():
                return windows.stdout.splitlines()[0]
        time.sleep(0.2)
    raise RuntimeError("Timed out waiting for the OpenCPN chart window")


def capture_reference(viewer, version, config_version, retry_wait, cache, directory, view, frame, logs):
    directory.mkdir(exist_ok=True)
    target = directory / f"{view.id}.png"
    west, south, east, north = frame["extent_epsg_3857"]
    latitude = math.degrees(math.atan(math.sinh((south + north) / (2 * MERCATOR_RADIUS))))
    longitude = math.degrees((west + east) / (2 * MERCATOR_RADIUS))
    scale = SIZE[0] / ((east - west) * OPENCPN_MERCATOR_FACTOR)
    source, checksums = shape_input(cache, frame["active_resolution"])
    with tempfile.TemporaryDirectory(prefix="chart_api-opencpn-") as temporary:
        config = Path(temporary)
        shapes = config / "shapefiles"
        shapes.mkdir()
        for path in source:
            (shapes / path.name).symlink_to(path)
        # OpenCPN 5.10's software DC can misfill long or complex polygons.
        open_gl = view.id in {"worldwide", "amsterdam-ijmuiden", "stockholm", "venice", "melbourne"}
        (config / "opencpn.conf").write_text(f"""[Settings]
ConfigVersionString={config_version}
NavMessageShown=1
ShowChartBar=0
ShowStatusBar=0
ShowChartOutlines=0
OpenGL={int(open_gl)}
SoftwareGL={int(open_gl)}
[Settings/GlobalState]
FrameWinX={SIZE[0]}
FrameWinY={SIZE[1]}
FrameWinPosX=0
FrameWinPosY=0
FrameMax=0
[Directories]
BaseShapefileDir={shapes}
[Canvas]
CanvasConfig=0
[Canvas/CanvasConfig1]
canvasVPLatLon={latitude:.14g},{longitude:.14g}
canvasVPScale={scale:.14g}
canvasbFollow=0
canvasShowGrid=0
canvasShowOutlines=0
canvasShowAIS=0
""", encoding="utf-8")
        command = [*viewer, "-c", str(config)]
        if not open_gl:
            command.append("-G")
        reference_env = dict(os.environ, LIBGL_ALWAYS_SOFTWARE="1")
        app_log = config / "opencpn.log"
        with (logs / f"{view.id}-opencpn-launch.log").open("w", encoding="utf-8") as capture_log:
            with subprocess.Popen(command, cwd=config, env=reference_env, stdout=capture_log,
                                  stderr=subprocess.STDOUT) as application:
                try:
                    window = wait_for_window(application, version, app_log)
                    subprocess.run(["xdotool", "windowsize", "--sync", window,
                                    str(SIZE[0]), str(SIZE[1])], check=True, timeout=15)
                    # The shape index loads asynchronously. Resizing asks for a
                    # repaint, and the coast samples distinguish the real layer
                    # from OpenCPN's startup background.
                    deadline = time.monotonic() + max(35, retry_wait * 4)
                    with Image.open(logs.parent / frame["image"]) as current:
                        current = current.convert("RGB")
                    while True:
                        time.sleep(retry_wait)
                        for width in (SIZE[0] - 1, SIZE[0]):
                            subprocess.run(["xdotool", "windowsize", "--sync", window,
                                            str(width), str(SIZE[1])], check=True, timeout=15)
                        time.sleep(0.5)
                        subprocess.run(["import", "-window", window, target], check=True, timeout=30)
                        with Image.open(target) as reference:
                            ready = reference.size == SIZE and surfaces_agree(
                                compare_surface_pixels(current, reference.convert("RGB")))
                        if ready or time.monotonic() >= deadline:
                            break
                finally:
                    if application.poll() is None:
                        application.terminate()
                        try:
                            application.wait(timeout=10)
                        except subprocess.TimeoutExpired:
                            application.kill()
                    if app_log.is_file():
                        shutil.copy2(app_log, logs / f"{view.id}-opencpn.log")
    with Image.open(target) as result:
        if result.size != SIZE or result.format != "PNG":
            raise RuntimeError(f"Expected OpenCPN PNG viewport of {SIZE}")
    target.with_suffix(".json").write_text(json.dumps({
        "opencpn_version": version, "opencpn_projected_pixels_per_metre": scale,
        "match": "Mercator viewport requested using OpenCPN camera settings",
        "render_backend": "OpenGL software Mesa" if open_gl else "wxWidgets software DC",
        "extent_epsg_3857": frame["extent_epsg_3857"], "center_lonlat": [longitude, latitude],
        "source_sha256": checksums,
    }, indent=2) + "\n", encoding="utf-8")


def verify_reference(source, reference, frame, selected_level):
    record = json.loads(reference.with_suffix(".json").read_text(encoding="utf-8"))
    _, checksums = shape_input(source, selected_level)
    if record["source_sha256"] != checksums:
        raise RuntimeError(f"OpenCPN reference source differs from BBN source for {frame['id']}")
    old_bounds = record["extent_epsg_3857"]
    current = frame["extent_epsg_3857"]
    tolerance = (current[2] - current[0]) / SIZE[0] * 4
    if len(old_bounds) != 4 or max(abs(a - b) for a, b in zip(old_bounds, current)) > tolerance:
        raise RuntimeError(f"OpenCPN reference extent differs by more than four pixels for {frame['id']}")
    if not str(record["opencpn_version"]).strip():
        raise RuntimeError("OpenCPN reference version is missing")
    return record


def compare_surface_pixels(chart_api, reference):
    # Sample colors well away from toolbars. Match only flat palette colors so
    # coast antialiasing and OpenCPN controls do not count as mismatches.
    def surface(rgb, land, water):
        if all(abs(a - b) < 8 for a, b in zip(rgb, land)):
            return "land"
        if all(abs(a - b) < 8 for a, b in zip(rgb, water)):
            return "water"
        return None

    matched = 0
    classified = 0
    count = 0
    reference_land = 0
    for y in range(48, SIZE[1] - 60, 3):
        for x in range(60, SIZE[0] - 100, 3):
            native = surface(chart_api.getpixel((x, y)), CHART_API_DAY_LAND, CHART_API_DAY_WATER)
            upstream = surface(reference.getpixel((x, y)), OPENCPN_DAY_LAND, OPENCPN_DAY_WATER)
            count += 1
            if native and upstream:
                classified += 1
                reference_land += upstream == "land"
                matched += native == upstream
    return {
        "samples": count, "joint_land_or_water_samples": classified,
        "matched_samples": matched, "reference_land_samples": reference_land,
        "match_fraction": matched / max(1, classified),
    }


def surfaces_agree(observed):
    return (observed["joint_land_or_water_samples"] >= observed["samples"] * 0.60
            and observed["match_fraction"] >= 0.95)


def compare_reference(root, cache, output, view, frame):
    path = root / f"{view.id}.png"
    if not path.exists():
        return False
    record = verify_reference(cache, path, frame, frame["active_resolution"])
    with Image.open(output / frame["image"]) as chart_api, Image.open(path) as reference:
        if reference.size != SIZE or reference.format != "PNG":
            raise RuntimeError(f"OpenCPN viewport crop must be PNG {SIZE}")
        comparison = Image.new("RGB", (2 * SIZE[0] + 8, SIZE[1] + 52), "#e9edf0")
        surface = compare_surface_pixels(chart_api.convert("RGB"), reference.convert("RGB"))
        if not surfaces_agree(surface):
            raise RuntimeError(f"OpenCPN comparison diverged geographically for {view.id}: {surface}")
        comparison.paste(chart_api, (0, 26))
        comparison.paste(reference, (SIZE[0] + 8, 26))
        labels = ImageDraw.Draw(comparison)
        labels.text((8, 7), f"BBN Chartplotter · {view.title} · {view.level}", fill="#192726")
        labels.text((SIZE[0] + 16, 7), f"OpenCPN {record['opencpn_version']} · {view.level}", fill="#192726")
        labels.text((8, SIZE[1] + 31), OSM_CREDIT, fill="#192726")
        target = output / "comparisons" / f"{view.id}-comparison.png"
        comparison.save(target)
    frame["opencpn"] = {**record, "image_sha256": sha256(path), "comparison": str(target.relative_to(output)),
                        "comparison_sha256": sha256(target), "surface_samples": surface}
    return True


def verify_changes(output, views):
    by_id = {view["id"]: view for view in views}
    for a, b in (("helsinki", "helsinki-dusk"), ("helsinki-dusk", "helsinki-night"),
                 ("melbourne", "melbourne-tilted"), ("antimeridian-fiji", "antimeridian-fiji-rotated")):
        if a in by_id and b in by_id:
            with Image.open(output / by_id[a]["image"]) as first, Image.open(output / by_id[b]["image"]) as second:
                if ImageChops.difference(first.convert("RGB"), second.convert("RGB")).getbbox() is None:
                    raise RuntimeError(f"Expected different frames for {a} and {b}")


def write_report(output, args, viewer, cache, views, measurements):
    provenance = json.loads((cache / "basemap" / "manifest.json").read_text(encoding="utf-8"))
    manifest = {
        "revision": args.revision, "plotter_sha256": sha256(viewer[0]), "architecture": platform.machine(),
        "kernel": platform.release(), "capture_utc": datetime.now(timezone.utc).isoformat(),
        "software_vulkan": os.environ.get("VK_DRIVER_FILES", ""),
        "catalogue": REVISION, "attribution": OSM_CREDIT,
        "source_manifest": provenance, "views": views, "measurements": measurements,
    }
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    lines = ["## OSM basemap visual regression", "",
             f"Captured {len(views)} views on `{platform.machine()}`.",
             "", "| View | Displayed basemap | Vulkan snapshot | OpenCPN comparison |",
             "| --- | --- | --- | --- |"]
    for view in views:
        native = f"[PNG]({view['image']})"
        comparison = (f"[PNG]({view['opencpn']['comparison']})"
                      if isinstance(view["opencpn"], dict) else "—")
        lines.append(f"| {view['title']} | {view['active_resolution']} | {native} | {comparison} |")
    if "preparation" in measurements:
        prep = measurements["preparation"]
        cold = prep["cold_prepared_wall_seconds"]
        warm = prep["warm_median_wall_seconds"]
        lines += ["", f"Cold preparation {cold:.3f} s. Median warm preparation {warm:.3f} s.",
                  "Cold preparation starts without prepared geometry. The OS page cache was left intact."]
    if "frames" in measurements:
        totals = measurements["frames"]["increment_enabled_minus_disabled_ms"]
        lines += ["", "Median enabled-minus-disabled Vulkan timings in milliseconds",
                  "", *[f"- {key}: {value:.3f}" for key, value in totals.items()]]
    lines += ["", OSM_CREDIT]
    (output / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cache-dir", required=True, type=Path)
    parser.add_argument("--install", choices=("none", *LEVELS, "all"), default="none")
    parser.add_argument("--levels", default=",".join(LEVELS), help="Installed comma-separated resolution levels")
    parser.add_argument("--official", action="store_true", help="Seed and verify official overlap cases online")
    parser.add_argument("--benchmark", action="store_true")
    parser.add_argument("--frames", type=int, default=120)
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--prepare-jobs", type=int, default=4)
    reference_mode = parser.add_mutually_exclusive_group()
    reference_mode.add_argument("--opencpn-references", type=Path, help="Directory of matching OpenCPN PNG and JSON pairs")
    reference_mode.add_argument("--capture-opencpn", help="OpenCPN executable and any preconfigured wrapper parameters")
    parser.add_argument("--opencpn-version", default="5.10.2")
    parser.add_argument("--opencpn-config-version", default="Version 5.10.2 Build 2024-09-11")
    parser.add_argument("--opencpn-wait", type=int, default=8, help="Wait for the OpenCPN asynchronous shape index")
    parser.add_argument("--revision", default=os.environ.get("GITHUB_SHA", "Unspecified"))
    args = parser.parse_args()
    if min(args.repetitions, args.frames, args.opencpn_wait) < 1 or not 1 <= args.prepare_jobs <= 64:
        parser.error("positive frame and repetition counts and 1–64 preparation workers required")
    available = args.levels.split(",")
    if args.install != "none":
        available = LEVELS if args.install == "all" else LEVELS[:LEVELS.index(args.install) + 1]
    if set(available) - set(LEVELS):
        parser.error("--levels must contain supported resolution names")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        parser.error("use an empty output directory")
    for subdirectory in ("logs", "images", "comparisons"):
        (output / subdirectory).mkdir()
    viewer = [args.viewer.resolve(strict=True)]
    cache = args.cache_dir.resolve()
    cache.mkdir(parents=True, exist_ok=True)
    if args.install != "none":
        run([*viewer, "--cache-dir", cache, "--install-basemap", args.install,
             "--prepare-jobs", args.prepare_jobs, "--profile"], output / "logs" / "install.log", timeout=7200)
    run([*viewer, "--cache-dir", cache, "--basemap-status", "--offline"], output / "logs" / "status.log")
    measurements = {}
    prepared_path = cache / "basemap" / "prepared"
    before_views = cache_files(prepared_path)
    if not before_views:
        raise RuntimeError("No prepared basemap data is available to capture")
    views = []
    for view in BASEMAP_VIEWS:
        frame = snapshot(viewer, cache, output, view, available)
        if view.opencpn and frame["active_resolution"] == view.level:
            if args.capture_opencpn:
                references = output / "opencpn"
                capture_reference(shlex.split(args.capture_opencpn), args.opencpn_version, args.opencpn_config_version,
                                  args.opencpn_wait, cache, references, view, frame, output / "logs")
                compare_reference(references, cache, output, view, frame)
            elif args.opencpn_references:
                compare_reference(args.opencpn_references, cache, output, view, frame)
        views.append(frame)
    fallback_view = BASEMAP_VIEWS[0]
    views.append(snapshot(viewer, cache, output, fallback_view, (), stamp="worldwide-natural-earth", disable=True))
    if "full" in available:
        with tempfile.TemporaryDirectory(prefix="chart_api-basemap-full-only-", dir=cache.parent) as temporary:
            partial = Path(temporary)
            full = partial / "basemap" / "prepared" / "full"
            full.mkdir(parents=True)
            os.link(cache / "basemap" / "prepared" / "full" / "mesh.sqlite", full / "mesh.sqlite")
            views.append(snapshot(viewer, partial, output, fallback_view, ("full",), stamp="worldwide-full-only"))
            full_view = next(view for view in BASEMAP_VIEWS if view.level == "full")
            views.append(snapshot(viewer, partial, output, full_view, ("full",), stamp="venice-full-only"))
    if args.official:
        for view in OFFICIAL_VIEWS:
            snapshot(viewer, cache, output, view, available, stamp=view.id + "-seed", online=True)
            views.append(snapshot(viewer, cache, output, view, available))
    verify_changes(output, views)
    if before_views != cache_files(prepared_path):
        raise RuntimeError("Viewport, palette or chart changes rewrote prepared basemap mesh files")
    if args.benchmark:
        measurements["preparation"] = preparation_benchmark(viewer, cache, output, args.prepare_jobs)
        measurements["frames"] = frame_benchmark(viewer, cache, output, available, args.frames, args.repetitions)
    write_report(output, args, viewer, cache, views, measurements)


if __name__ == "__main__":
    main()
