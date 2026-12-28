#!/usr/bin/env python3
"""Capture both plotters using the same ENC archives, camera and Vulkan display."""

import argparse
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import subprocess
import tempfile
import time
import zipfile

from PIL import ImageChops

from viewer_options import viewer_options
from compare_native_portrayal import Area, SIZE, compose, coordinate_list, download, read_png, sha256, snapshot_bounds
from compare_osm_basemap import OPENCPN_MERCATOR_FACTOR, shape_input, wait_for_window
from update_elwis_coverage import catalogue as exchange_coverage

NOAA_ENC = "https://charts.noaa.gov/ENCs/"
RIJKSWATERSTAAT_ENC = ("https://www.vaarweginformatie.nl/fdd/main/wicket/resource/"
                      "org.apache.wicket.Application/downloadfileResource?fileId=4825590565")
VALIDATION_ERROR = re.compile(r"Validation Error|VUID-[^ ]+|SYNC-HAZARD|ERROR: (AddressSanitizer|LeakSanitizer)|runtime error:")
COVERAGE = re.compile(r"^Ready with (\d+) ENC cell\(s\)", re.M)
OFFLINE_ENV = {**os.environ, **{key: "http://127.0.0.1:1" for key in
               ("http_proxy", "https_proxy", "all_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY")},
               "no_proxy": "", "NO_PROXY": ""}


@dataclass(frozen=True)
class Region:
    identifier: str
    title: str
    longitude: float
    latitude: float
    ground_resolutions: tuple
    noaa_cells: tuple = ()
    inland: tuple = ()


REGIONS = (
    Region("gulf", "Gulf of Mexico and Florida Straits", -82.6, 24.65, (4610, 2000, 1000, 500, 250, 50),
           ("US1GLBCF", "US2GOACD", "US3FL1BE", "US4FL1FQ", "US2ATLMB", "US3FL1CG", "US4FL2AI", "US5MIACC")),
    Region("caribbean", "Caribbean and the San Juan approaches", -66.115, 18.458, (1000, 100, 10),
           ("US3PR1BB", "US4PR1DI", "US5SJUDD")),
    Region("new-york", "US East Coast and New York Harbor", -74.022, 40.695,
           (4610, 2000, 1000, 500, 250, 100, 50, 10, 2, 0.5),
           ("US2ATLPC", "US3NY1AE", "US4NY1AQ", "US5NYCDG", "US4NJ1FF", "US5NJ1TN", "US5NYCBG")),
    Region("boston", "Boston Harbor and marina approaches", -71.024, 42.347, (100, 10, 2, 0.5),
           ("US2ATLPD", "US3MA1CB", "US4MA1HC", "US5BOSCD", "US5BOSCE", "US5BOSCF")),
    Region("offshore-atlantic", "Open Atlantic off New Jersey", -73.6, 39.05, (500, 100, 10),
           ("US2ATLPC", "US3NJ1AB")),
    Region("offshore-pacific", "Open Pacific isolated rocks", -174.83986, -0.9875914, (1000, 100, 10),
           ("US1GLBAA",)),
    Region("german-rhine", "Rhine at Koblenz", 7.604, 50.358, (100, 10, 2, 0.5),
           inland=("elwis", "7.56,50.32,7.66,50.38")),
    Region("mississippi", "Mississippi River at Memphis", -90.078, 35.151, (100, 10, 2, 0.5),
           inland=("usace", "-90.13,35.10,-90.03,35.20")),
    Region("helsinki", "Helsinki and the Gulf of Finland", 24.985, 60.145, (250, 100, 10, 2)),
    Region("amsterdam", "Amsterdam approaches on the North Sea Canal", 4.674, 52.427, (250, 100, 10, 2)),
    Region("northern-norway", "Northern Norway off Tromsø", 18.965, 69.667, (250, 100, 10, 2)),
)
BENCHMARK_VIEWS = {("gulf", 4610), ("new-york", 4610), ("new-york", 10), ("boston", 2)}
OPENCPN_VIEWS = {("gulf", 4610), ("new-york", 4610), ("new-york", 10)}


def measured(command, log, *, offline=True, timeout=360):
    args = [str(arg) for arg in command]
    with log.open("w", encoding="utf-8") as stream:
        print(shlex.join(args), file=stream, flush=True)
        started = time.monotonic()
        # Wait for this child specifically so CPU, peak RSS and block I/O are
        # unaffected by other captures. waitid leaves wait4 accounting intact.
        with subprocess.Popen(args, stdout=stream, stderr=subprocess.STDOUT,
                              env=OFFLINE_ENV if offline else None, start_new_session=True) as child:
            try:
                while os.waitid(os.P_PID, child.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT) is None:
                    if time.monotonic() - started >= timeout:
                        raise TimeoutError(f"Capture exceeded {timeout}s: {log}")
                    time.sleep(0.01)
            except BaseException:
                # The interaction wrapper spawns its own plotter and X11 tools.
                # Terminate the whole session's process group before reaping its leader.
                try:
                    os.killpg(child.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                raise
            finally:
                _, status, usage = os.wait4(child.pid, 0)
                child.returncode = os.waitstatus_to_exitcode(status)
        seconds = time.monotonic() - started
    result = log.read_text(encoding="utf-8", errors="replace")
    if child.returncode or VALIDATION_ERROR.search(result):
        raise RuntimeError(f"Capture failed ({child.returncode}): {log}\n{result[-3000:]}")
    metrics = {
        "wall_seconds": seconds,
        "mean_active_cpu_cores": (usage.ru_utime + usage.ru_stime) / seconds,
        "peak_rss_kib": usage.ru_maxrss,
        "filesystem_input_blocks": usage.ru_inblock,
        "filesystem_output_blocks": usage.ru_oublock,
    }
    profile = re.search(r"^Profile: ([^\n]+)$", result, re.M)
    if profile:
        metrics["renderer"] = {key: int(value) if value.isdecimal() else float(value) for key, value in
                               re.findall(r"(\w+)=([\d.+eE-]+)", profile[1])}
    managed = re.search(r"^Managed estimates, current/peak KiB CPU \d+/(\d+), preparation \d+/\d+, Vulkan \d+/(\d+)",
                        result, re.M)
    if managed:
        metrics["peak_managed_cpu_kib"] = int(managed[1])
        metrics["peak_managed_vulkan_kib"] = int(managed[2])
    device = re.search(r"^Vulkan device (.+)$", result, re.M)
    if device:
        metrics["vulkan_device"] = device[1]
    basemap = re.search(r"^Basemap runtime \| resolution ([\w-]+)", result, re.M)
    if basemap:
        metrics["basemap_resolution"] = basemap[1]
    return result, metrics


def prepare_source(args, region, raw, log_dir, catalogue):
    if region.identifier in args.enc_dir:
        directory = args.enc_dir[region.identifier].resolve(strict=True)
        files = [path for path in directory.rglob("*") if path.is_file()]
        if not any(path.suffix.lower() in (".000", ".zip") for path in files):
            raise RuntimeError(f"No local ENC archives or base cells in {directory}")
        # Copy once so neither binary depends on a working directory that may change.
        chart_directory = raw / "charts"
        shutil.copytree(directory, chart_directory)
        return [chart_directory], chart_directory
    if region.noaa_cells:
        directory = raw / "noaa"
        directory.mkdir()
        for cell in region.noaa_cells:
            archive = directory / f"{cell}.zip"
            existing = args.noaa_seed / archive.name if args.noaa_seed else None
            if existing and existing.is_file():
                shutil.copyfile(existing, archive)
            else:
                download(NOAA_ENC + archive.name, archive, log_dir / f"source-{cell}.log")
        return [value for cell in region.noaa_cells for value in ("--cell", cell)], directory
    if region.inland:
        provider, bounds = region.inland
        flags = ["--chart-provider", provider, f"--area={bounds}"]
        seed = args.inland_seed / region.identifier / "providers" if args.inland_seed else None
        if seed and seed.is_dir():
            shutil.copytree(seed, raw / "providers")
        else:
            text, _ = measured([args.candidate, *flags, "--cache-dir", raw, "--catalogue", catalogue,
                                "--no-relief", "--prepare-only", "--prepare-jobs", args.jobs],
                               log_dir / "source-provider.log", offline=False, timeout=900)
            if not COVERAGE.search(text) or int(COVERAGE.search(text)[1]) == 0:
                raise RuntimeError(f"No ENC cells were acquired: {log_dir / 'source-provider.log'}")
        return flags, raw / "providers"
    if region.identifier == "amsterdam":
        archive = args.rws_archive or raw / "rijkswaterstaat-2026-11-13.zip"
        if not args.rws_archive:
            # This national exchange set is much larger than the NOAA cell ZIPs.
            measured(["curl", "--fail", "--location", "--silent", "--show-error", "--connect-timeout", "15",
                      "--max-time", "150", "--retry", "2", "--retry-max-time", "300", "--output", archive,
                      RIJKSWATERSTAAT_ENC], log_dir / "source-rijkswaterstaat.log", offline=False, timeout=465)
        charts = raw / "charts"
        with zipfile.ZipFile(archive) as exchange:
            with exchange.open("ENC_ROOT/CATALOG.031") as data:
                coverage = exchange_coverage(data)
            # This west-canal cell prepares on both revisions. Two neighboring
            # cells hit the existing area pattern repetition limit on the base.
            cell = "1R7NK000"
            if cell not in coverage:
                raise RuntimeError(f"Missing ENC cell {cell} in {archive}")
            for member in exchange.namelist():
                parts = Path(member).parts
                if len(parts) >= 2 and parts[0] == "ENC_ROOT" and parts[1] == cell:
                    if not (charts / member).resolve().is_relative_to(charts):
                        raise RuntimeError(f"Unsafe member in {archive.name}")
                    exchange.extract(member, charts)
        return [charts], charts
    return ["--basemap-only"], None


def meshes(cache):
    return {str(path.relative_to(cache)): (path.stat().st_size, path.stat().st_mtime_ns)
            for path in cache.glob("dataset-generations/*/*/*/*/*.mesh")}


def ready_count(log):
    return max((int(count) for count in COVERAGE.findall(log)), default=0)


def viewport_argument(coordinates):
    west, south, east, north = coordinates
    # An east longitude below the west longitude represents a viewport that
    # crosses the date line. Keep the requested projected size and center.
    bounds = (math.remainder(west, 360), south, math.remainder(east, 360), north)
    return "--view=" + coordinate_list(bounds)


def capture(viewer, cache_flags, area, projected, view_flags, path, logs, frames, nautical, orientation=None,
            *, explicit_native=True):
    portrayal = ["--portrayal", "native"] if explicit_native else []
    command = [viewer, *cache_flags, *view_flags, *portrayal, "--palette", "day",
               "--symbols", "traditional", "--no-relief", "--size", f"{SIZE[0]}x{SIZE[1]}",
               "--frames", frames, "--snapshot", path, "--profile"]
    if orientation:
        command += ["--rotation", orientation[0], "--tilt", orientation[1]]
    log, profile = measured(command, logs)
    if "Saved Vulkan snapshot" not in log or (nautical and ready_count(log) == 0):
        raise RuntimeError(f"Expected a Vulkan frame with chart coverage for {area.title}: {logs}")
    if orientation is None:
        profile["extent_epsg_3857"] = snapshot_bounds(log, projected)
    return read_png(path), profile


def capture_opencpn(args, archives, area, target, launch_log, basemap_resolution=None):
    with tempfile.TemporaryDirectory(prefix="chart_api-opencpn-enc-") as temporary:
        config = Path(temporary)
        charts = config / "charts"
        charts.mkdir()
        for path in archives:
            with zipfile.ZipFile(path) as archive:
                if any(not (charts / path.stem / name).resolve().is_relative_to(charts) for name in archive.namelist()):
                    raise RuntimeError(f"Unsafe member in {path.name}")
                archive.extractall(charts / path.stem)
        shapes = config / "shapefiles"
        shapes.mkdir()
        if args.basemap_cache and basemap_resolution in {"low", "medium", "high", "full"}:
            sources, _ = shape_input(args.basemap_cache, basemap_resolution)
            for source in sources:
                (shapes / source.name).symlink_to(source)
        pixels_per_metre = 1 / (area.projected_metres_per_pixel * OPENCPN_MERCATOR_FACTOR)
        (config / "opencpn.conf").write_text(f"""[Settings]
ConfigVersionString=Version {args.opencpn_version} Build 2024-09-11
NavMessageShown=1
ShowChartBar=0
ShowStatusBar=0
ShowChartOutlines=0
OpenGL=1
SoftwareGL=1
[Settings/GlobalState]
FrameWinX={SIZE[0]}
FrameWinY={SIZE[1]}
FrameWinPosX=0
FrameWinPosY=0
FrameMax=0
[Directories]
BaseShapefileDir={shapes}
[ChartDirectories]
ChartDir1={charts}^
[Canvas]
CanvasConfig=0
[Canvas/CanvasConfig1]
canvasVPLatLon={area.latitude:.14g},{area.longitude:.14g}
canvasVPScale={pixels_per_metre:.14g}
canvasbFollow=0
canvasShowGrid=0
canvasShowOutlines=0
canvasShowAIS=0
""", encoding="utf-8")
        app_log = config / "opencpn.log"
        with launch_log.open("w", encoding="utf-8") as log, subprocess.Popen(
            [*shlex.split(args.opencpn), "-D", "-c", str(config)], stdout=log, stderr=subprocess.STDOUT,
            env={**OFFLINE_ENV, "LIBGL_ALWAYS_SOFTWARE": "1"}, cwd=config,
        ) as application:
            try:
                window = wait_for_window(application, args.opencpn_version, app_log)
                for width in (SIZE[0] - 1, SIZE[0]):
                    subprocess.run(["xdotool", "windowsize", "--sync", window, str(width), str(SIZE[1])],
                                   check=True, timeout=15)
                time.sleep(2)
                subprocess.run(["import", "-window", window, target], check=True, timeout=30)
                if not any(config.rglob("*.S57")) and not any(config.rglob("*.s57")):
                    raise RuntimeError("OpenCPN did not produce a cache for its ENC inputs")
            finally:
                if application.poll() is None:
                    application.terminate()
                    try:
                        application.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        application.kill()
                if app_log.is_file():
                    shutil.copyfile(app_log, launch_log.with_name(launch_log.stem + "-application.log"))
    return read_png(target), pixels_per_metre


def run_region(args, region, root, catalogue, run):
    logs = args.output / "logs" / region.identifier
    images = args.output / "images" / region.identifier
    logs.mkdir(parents=True)
    images.mkdir(parents=True)
    raw = root / region.identifier / "download"
    raw.mkdir(parents=True)
    chart_flags, source = prepare_source(args, region, raw, logs, catalogue)
    if source is not None:
        archives = [path for path in sorted(source.rglob("*")) if path.is_file() and
                    (path.suffix.lower() == ".zip" or re.fullmatch(r"\.\d{3}", path.suffix))]
        if not archives:
            raise RuntimeError(f"No validated chart archive or cell inputs found in {source}")
    else:
        archives = []
    run["kind"] = "ENC" if source is not None else "basemap geographic control (no ENC)"
    for archive in archives:
        run["sources"][str(archive.relative_to(source))] = sha256(archive)
    caches = {}
    prepared = {}
    for label, binary in (("before", args.baseline), ("after", args.candidate)):
        cache = root / region.identifier / label
        cache.mkdir()
        for name in ("noaa", "providers"):
            if (raw / name).is_dir():
                shutil.copytree(raw / name, cache / name)
        if args.basemap_cache:
            (cache / "basemap").symlink_to(args.basemap_cache / "basemap", target_is_directory=True)
        caches[label] = ["--cache-dir", cache, "--catalogue", catalogue, "--offline", "--prefetch-nm", "0",
                         "--prepare-jobs", args.jobs, *chart_flags]
        if source is None:
            continue
        command = [binary, *caches[label], "--prepare-only", "--no-relief", "--profile"]
        outputs = {}
        run["preparation"][label] = outputs
        old_meshes = {}
        for phase in ("cold", "warm"):
            log, result = measured(command, logs / f"{label}-prepare-{phase}.log", timeout=900)
            new_meshes = meshes(cache)
            count = ready_count(log)
            if not count or not new_meshes:
                raise RuntimeError(f"Missing prepared ENC cells or meshes: {logs / f'{label}-prepare-{phase}.log'}")
            if phase == "warm" and (new_meshes != old_meshes or re.search(r"^Preprocessing ", log, re.M)):
                raise RuntimeError(f"Warm start rebuilt an ENC mesh: {logs / f'{label}-prepare-{phase}.log'}")
            outputs[phase] = {**result, "cells": count, "mesh_count": len(new_meshes),
                              "mesh_bytes": sum(size for size, _ in new_meshes.values())}
            old_meshes = new_meshes
        prepared[label] = old_meshes
    if source is not None and run["preparation"]["before"]["warm"]["cells"] != run["preparation"]["after"]["warm"]["cells"]:
        raise RuntimeError(f"Prepared ENC cell count differs for {region.title}")

    rotations = [(False, None), (True, (27, 45))]
    for ground in region.ground_resolutions:
        if args.scale and ground not in args.scale:
            continue
        projected_scale = ground / math.cos(math.radians(region.latitude))
        identifier = f"{region.identifier}-{ground:g}-mpp"
        area = Area(identifier, f"{region.title} | {ground:g} ground m/px", region.longitude, region.latitude,
                    projected_scale)
        projected, coordinates = area.viewport()
        view_flags = [viewport_argument(coordinates)]
        for oriented, orientation in rotations if ground == 10 and args.orientations and source is not None else rotations[:1]:
            stem = f"{identifier}-rotated-tilted" if oriented else identifier
            frames = args.frames if (region.identifier, ground) in BENCHMARK_VIEWS and not oriented else 1
            images_by_label = {}
            record = {"id": stem, "ground_metres_per_pixel": ground, "projected_metres_per_pixel": projected_scale,
                      "rotated_tilted_degrees": orientation, "expected_extent_epsg_3857": projected, "frames": frames}
            run["views"].append(record)
            for label, binary in (("before", args.baseline), ("after", args.candidate)):
                png = images / f"{stem}-{label}.png"
                image, metrics = capture(binary, caches[label], area, projected, view_flags, png,
                                         logs / f"{stem}-{label}.log", frames, source is not None, orientation)
                record[label] = {"path": str(png.relative_to(args.output)), "sha256": sha256(png), **metrics}
                images_by_label[label] = image
            comparison = images / f"{stem}-comparison.png"
            compose(area, images_by_label["before"], images_by_label["after"], projected,
                    "", comparison, "Candidate", native_title="Baseline")
            record["comparison"] = str(comparison.relative_to(args.output))
            record["difference_bbox_px"] = ImageChops.difference(images_by_label["before"], images_by_label["after"]).getbbox()
            if (args.opencpn and not oriented and region.noaa_cells and region.identifier not in args.enc_dir
                    and (region.identifier, ground) in OPENCPN_VIEWS):
                reference = images / f"{stem}-opencpn.png"
                try:
                    opencpn, pixels_per_metre = capture_opencpn(
                        args, archives, area, reference, logs / f"{stem}-opencpn.log",
                        record["after"].get("basemap_resolution"))
                    comparison = images / f"{stem}-opencpn-comparison.png"
                    compose(area, images_by_label["after"], opencpn, projected, "", comparison,
                            f"OpenCPN {args.opencpn_version}", native_title="Candidate")
                    record["opencpn"] = {"reference": str(reference.relative_to(args.output)),
                                         "comparison": str(comparison.relative_to(args.output)),
                                         "sha256": sha256(reference), "version": args.opencpn_version,
                                         "requested_projected_pixels_per_metre": pixels_per_metre}
                except (RuntimeError, OSError, subprocess.SubprocessError) as error:
                    record["opencpn"] = {"unavailable": str(error)}
                    print(f"OpenCPN {stem}: {error}", flush=True)

    if source is not None and args.check_settings and region.identifier in {"boston", "new-york"}:
        run["runtime_settings"] = {}
        ground = 4610 if region.identifier == "new-york" else 10
        area = Area(region.identifier, region.title, region.longitude, region.latitude,
                    ground / math.cos(math.radians(region.latitude)))
        extent, coordinates = area.viewport()
        flags = [viewport_argument(coordinates)]
        settings_by_mode = {
            "default": [],
            "standard": ["--declutter", "standard"],
            "overview": ["--declutter", "overview", "--symbol-density", 50, "--sounding-density", 50],
            "full": ["--declutter", "full", "--symbol-density", 150, "--sounding-density", 125],
        }
        default_image = None
        for mode, settings in settings_by_mode.items():
            log = logs / f"settings-{mode}.log"
            image, metrics = capture(args.candidate, [*caches["after"], *settings], area, extent, flags,
                                     images / f"settings-{mode}.png", log, 2, True, explicit_native=False)
            run["runtime_settings"][mode] = metrics
            if re.search(r"^Preprocessing ", log.read_text(encoding="utf-8"), re.M):
                raise RuntimeError(f"Changing declutter settings rebuilt an ENC mesh: {log}")
            if mode == "default":
                default_image = image
            if mode == "standard":
                identical = ImageChops.difference(default_image, image).getbbox() is None
                metrics["matches_default_pixels"] = identical
                if not identical:
                    raise RuntimeError(f"Default decluttering differs from explicit Standard: {log}")

    if source is not None and args.motion and region.identifier in {"gulf", "new-york", "boston"}:
        ground = 4610 if region.identifier in {"gulf", "new-york"} else 10
        area = Area(region.identifier, region.title, region.longitude, region.latitude,
                    ground / math.cos(math.radians(region.latitude)))
        _, coordinates = area.viewport()
        replay = Path(__file__).with_name("replay_scale_view.sh")
        run["interaction"] = {}
        for label, binary in (("before", args.baseline), ("after", args.candidate)):
            command = ["bash", replay, binary, *viewer_options(binary), *caches[label], "--profile", "--no-relief",
                       "--size", f"{SIZE[0]}x{SIZE[1]}", viewport_argument(coordinates)]
            log = logs / f"{label}-interaction.log"
            text, metrics = measured(command, log, timeout=180)
            if "renderer" not in metrics or metrics["renderer"].get("frames", 0) < 8:
                raise RuntimeError(f"Interaction did not present enough frames: {log}")
            if re.search(r"^Preprocessing ", text, re.M):
                raise RuntimeError(f"Interaction rebuilt an ENC mesh: {log}")
            run["interaction"][label] = metrics

    for label, old_meshes in prepared.items():
        if meshes(root / region.identifier / label) != old_meshes:
            raise RuntimeError(f"Rendering changed the {label} prepared meshes for {region.title}")


def summary(manifest, path):
    lines = ["# Paired scale portrayal measurements", "", f"Platform `{manifest['platform']}`.", "",
             "Each renderer measurement includes the complete offscreen-to-present path. Missing counters appear as `—`.",
             "Preparation is offline, and cold runs start without prepared ENC meshes. The OS page cache is shared.", "",
             "| View | Frames requested | Baseline CPU p50 / p95 / p99 ms | Candidate CPU p50 / p95 / p99 ms | Candidate annotations rendered |",
             "| --- | ---: | ---: | ---: | ---: |"]
    for run in manifest["regions"]:
        for view in run["views"]:
            if view["frames"] <= 1:
                continue
            def percentiles(profile):
                return " / ".join(f"{profile[key]:.3f}" if key in profile else "—"
                                  for key in ("cpu_p50_ms", "cpu_p95_ms", "cpu_p99_ms"))
            before = view.get("before", {}).get("renderer", {})
            after = view.get("after", {}).get("renderer", {})
            lines.append(f"| {view['id']} | {view['frames']} | {percentiles(before)} | {percentiles(after)} | "
                         f"{after.get('annotation_rendered', '—')} |")
    if manifest["failures"]:
        lines.extend(["", "## Incomplete captures", ""])
        lines.extend(f"- {name}. {message.splitlines()[0]}" for name, message in manifest["failures"].items())
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--work-dir", type=Path, required=True, help="empty directory for independent branch caches")
    parser.add_argument("--catalogue", type=Path, help="existing pinned IHO S-101 portrayal ZIP")
    parser.add_argument("--basemap-cache", type=Path, help="shared cache containing installed OSM basemap")
    parser.add_argument("--noaa-seed", type=Path, help="optional directory with previously downloaded NOAA ZIPs")
    parser.add_argument("--inland-seed", type=Path, help="optional root with REGION/providers acquisition directories")
    parser.add_argument("--rws-archive", type=Path, help="local copy of the Dutch ENC release for Amsterdam")
    parser.add_argument("--enc-dir", action="append", default=[], metavar="REGION=DIRECTORY",
                        help="locally authorized ENC exchange sets for a region")
    parser.add_argument("--region", choices=[region.identifier for region in REGIONS], action="append")
    parser.add_argument("--scale", type=float, action="append")
    parser.add_argument("--frames", type=int, default=120, help="presented frames for selected benchmark views")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--orientations", action="store_true", help="also capture 27° rotation and 45° tilt at 10 m/px")
    parser.add_argument("--motion", action="store_true", help="also replay matched interactive chart motion with xdotool")
    parser.add_argument("--check-settings", action="store_true", help="reopen prepared charts with all candidate declutter modes")
    parser.add_argument("--opencpn", help="optional OpenCPN command for matched NOAA references")
    parser.add_argument("--opencpn-version", default="5.10.2")
    parser.add_argument("--baseline-revision")
    parser.add_argument("--baseline-extra-profile", action="store_true",
                        help="record that the baseline build used the legacy measurement-only patch")
    parser.add_argument("--candidate-revision")
    args = parser.parse_args()
    fixture_dirs = {}
    for item in args.enc_dir:
        region, _, directory = item.partition("=")
        if not directory or region not in {location.identifier for location in REGIONS} or region in fixture_dirs:
            parser.error(f"supply one REGION=DIRECTORY for a known region: {item}")
        fixture_dirs[region] = Path(directory)
    args.enc_dir = fixture_dirs
    for attr in ("baseline", "candidate", "output", "work_dir", "catalogue", "basemap_cache", "noaa_seed", "inland_seed",
                 "rws_archive"):
        value = getattr(args, attr)
        if value:
            setattr(args, attr, value.resolve())
    for directory in (args.work_dir, args.output):
        directory.mkdir(parents=True, exist_ok=True)
        if any(directory.iterdir()):
            parser.error(f"use an empty directory: {directory}")
    if args.frames < 1 or args.jobs < 1:
        parser.error("frame and preparation job counts must be positive")
    if args.basemap_cache and not (args.basemap_cache / "basemap").is_dir():
        parser.error("--basemap-cache has no basemap directory")
    manifest = {"platform": os.uname().machine, "viewport_pixels": SIZE, "palette": "day", "regions": [], "failures": {},
                "baseline": {"revision": args.baseline_revision, "binary_sha256": sha256(args.baseline),
                             "legacy_profile_patch": args.baseline_extra_profile},
                "candidate": {"revision": args.candidate_revision, "binary_sha256": sha256(args.candidate)}}
    try:
        catalogue = args.catalogue or args.work_dir / "portrayal" / "Signed101_PC_2.1.0.zip"
        if args.catalogue is None:
            measured([args.candidate, "--cache-dir", args.work_dir, "--prepare-catalogue"],
                     args.output / "catalogue.log", offline=False)
        manifest["catalogue_sha256"] = sha256(catalogue)
        if args.basemap_cache and (args.basemap_cache / "basemap" / "manifest.json").is_file():
            manifest["basemap_manifest_sha256"] = sha256(args.basemap_cache / "basemap" / "manifest.json")
        for region in REGIONS:
            if args.region and region.identifier not in args.region:
                continue
            run = {"id": region.identifier, "center_lonlat": [region.longitude, region.latitude],
                   "sources": {}, "preparation": {}, "views": []}
            manifest["regions"].append(run)
            try:
                print(f"Capturing {region.title}", flush=True)
                run_region(args, region, args.work_dir, catalogue, run)
            except (RuntimeError, OSError, zipfile.BadZipFile, KeyError, ValueError) as error:
                manifest["failures"][region.identifier] = str(error)
                print(error, flush=True)
    finally:
        (args.output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        summary(manifest, args.output / "summary.md")
    if manifest["failures"]:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
