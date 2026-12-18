#!/usr/bin/env python3
"""Capture the same tilted camera with an empty, worldwide and locally refined cache."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from dataclasses import dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import re
import selectors
import shlex
import shutil
import sqlite3
import struct
import subprocess
import tempfile
import time


WIDTH, HEIGHT, TILT = 640, 400, 65
TILE_PIXELS = 460
LIGHT = 315
PROBE_LIGHT = (LIGHT + 180) % 360
BUNDLED_GRID = Path(__file__).resolve().parents[1] / "assets" / "gebco-2026-coarse.nc"
ETOPO = "https://oceanwatch.pifsc.noaa.gov/erddap/griddap/ETOPO_2022_v1_15s.nc?z"
VALIDATION_ERROR = re.compile(r"Validation Error|VUID-[^ ]+|SYNC-HAZARD|ERROR: (Address|Leak|Thread)Sanitizer|runtime error:")
RELIEF_EVENT = re.compile(r"^Relief (.+?) after ([\d.e+-]+) s", re.MULTILINE)
MANAGED_PEAKS = re.compile(
    r"^Managed estimates, current/peak KiB CPU \d+/(?P<cpu_peak_kib>\d+), "
    r"preparation \d+/(?P<preparation_peak_kib>\d+), Vulkan \d+/(?P<vulkan_peak_kib>\d+)"
    r"(?: \| shared limit (?P<shared_limit_kib>\d+) KiB)?", re.MULTILINE,
)


def longitude(tile_x, side):
    return 360 * (tile_x / side - 0.5)


def latitude(tile_y, side):
    return math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * tile_y / side))))


def wrapped(lon):
    return (lon + 180) % 360 - 180


@dataclass(frozen=True)
class Case:
    name: str
    lon: float
    lat: float
    zoom: int

    @property
    def side(self):
        return 1 << self.zoom

    def center(self):
        x = self.side * (self.lon + 180) / 360
        y = self.side * (1 - math.asinh(math.tan(math.radians(self.lat))) / math.pi) / 2
        return x, y

    def view(self):
        x, y = self.center()
        half_width = WIDTH / (2 * TILE_PIXELS)
        half_height = HEIGHT / (2 * TILE_PIXELS)
        return (
            wrapped(longitude(x - half_width, self.side)),
            latitude(y + half_height, self.side),
            wrapped(longitude(x + half_width, self.side)),
            latitude(y - half_height, self.side),
        )

    def view_argument(self):
        return "--view=" + ",".join(f"{value:.10f}" for value in self.view())

    def sample_tiles(self):
        center_x, center_y = self.center()
        x, y = round(center_x), round(center_y)
        nearby = [(column, row) for column in (x - 1, x) for row in (y - 1, y)]
        nearby.sort(key=lambda tile: math.hypot(tile[0] + 0.5 - center_x, tile[1] + 0.5 - center_y))
        return [(column % self.side, row) for column, row in nearby]


CASES = (
    Case("hawaii", -155.45, 19.47, 7),
    Case("open-pacific", -144.75, -20.5, 8),
    Case("antimeridian", 179.8, -16.5, 8),
    Case("new-york", -74.042, 40.667, 12),
)

MORE_CASES = (
    Case("world-overview", -30, 0, 1),
    Case("atlantic-basin", -37, 19, 2),
    Case("south-atlantic", -23, -33, 2),
    Case("pacific-basin", -170, 12, 2),
    Case("south-pacific", -142, -33, 2),
    Case("north-america", -100, 40, 3),
    Case("south-america", -62, -23, 3),
    Case("europe", 13, 48, 3),
    Case("australia", 134, -26, 3),
    Case("pacific-abyssal", -147.41875, 5.01875, 11),
    Case("atlantic-abyssal", -51.0, -43.0, 11),
    Case("pacific-seamount", -147.6854166, 6.4854166, 11),
    Case("east-pacific-rise", -110, -15, 6),
    Case("andes-peru-chile", -73, -22, 6),
    Case("andes", -68.7, -24, 7),
    Case("himalayas-tibet", 86.5, 30, 6),
    Case("alps", 11, 46.5, 8),
    Case("puerto-rico-trench", -65.75, 19.8, 8),
    Case("japan", 138, 36, 6),
    Case("mauna-loa", -155.62, 19.46, 10),
    Case("boston-harbor", -70.986, 42.3505, 11),
    Case("new-york-regional", longitude(301.5, 1024), latitude(385.5, 1024), 10),
    Case("chesapeake-bay", -76.15, 37.15, 9),
    Case("massachusetts-bay", -70.47, 42.32, 10),
    Case("san-francisco", -122.46, 37.79, 10),
    Case("vancouver", -123.15, 49.29, 10),
    Case("helsinki", 24.96, 60.12, 9),
    Case("amsterdam", 4.50, 52.41, 9),
    Case("norwegian-fjords", 6.67, 61.2, 9),
    Case("norwegian-sea", 8.0, 67.5, 4),
    Case("mediterranean", 17.95, 38.83, 6),
    Case("mediterranean-basin", 15.0, 37.0, 3),
    Case("rio-de-janeiro", -43.14, -22.97, 9),
    Case("peru", -77.4, -12.6, 8),
    Case("chile", -71.56, -33.05, 8),
    Case("caribbean", -65.4, 17.8, 7),
    Case("sydney", 151.24, -33.82, 9),
    Case("great-barrier-reef", 147.51, -18.84, 7),
    Case("new-zealand", 174.53, -36.3, 8),
    Case("mariana-trench", 142.2, 11.6, 8),
    Case("arctic", 16, 81, 6),
    Case("antarctic", -56.7, -73, 6),
    Case("mid-atlantic-ridge", -45.5, 24.8, 7),
    Case("rhine", 7.09, 50.73, 11),
    Case("mississippi", -89.94, 30.01, 11),
)


def sample_range(low, high, offset, span, stride):
    samples_per_degree = 240
    first = (low + offset) * samples_per_degree - 0.5
    last = (high + offset) * samples_per_degree - 0.5
    start = max(0, (math.floor(first / stride) - 1) * stride)
    stop = min(span * samples_per_degree - 1, (math.ceil(last / stride) + 1) * stride)
    return f"%5B{start}:{stride}:{stop}%5D"


def raw_tile(case, x, y, cache):
    return cache / "relief-v1" / "etopo" / str(case.zoom) / str(x) / f"{y}.nc"


def fetch_tile(case, x, y, cache, fixture_cache=None):
    target = raw_tile(case, x, y, cache)
    target.parent.mkdir(parents=True, exist_ok=True)
    if fixture_cache:
        source = raw_tile(case, x, y, fixture_cache)
        shutil.copy2(source, target)
        return {"tile": [case.zoom, x, y], "bytes": target.stat().st_size, "source": "local cache"}
    # Match the loader's padded XYZ subsets and NOAA's 0–360 longitude axis.
    pad = 3 / (64 if case.zoom >= 10 else 48)
    west = max(-180, longitude(x - pad, case.side))
    east = min(180, longitude(x + 1 + pad, case.side))
    north = latitude(y - pad, case.side)
    south = latitude(y + 1 + pad, case.side)
    stride = max(1, math.ceil(max(east - west, north - south) * 240 / 192))
    if x < case.side // 2:
        west, east = west + 360, min(0, east) + 360
    else:
        west = max(0, west)
    url = ETOPO + sample_range(south, north, 90, 180, stride) + sample_range(west, east, 0, 360, stride)
    partial = target.with_suffix(".part")
    begin = time.monotonic()
    subprocess.run(
        ["curl", "--fail", "--location", "--silent", "--show-error", "--retry", "2",
         "--max-time", "30", "--output", partial, url], check=True, timeout=100,
    )
    with partial.open("rb") as stream:
        if stream.read(3) != b"CDF":
            raise RuntimeError(f"NOAA did not return a NetCDF raster for {case.name}/{x}/{y}")
    partial.rename(target)
    return {"tile": [case.zoom, x, y], "bytes": target.stat().st_size, "seconds": time.monotonic() - begin}


def wait_with_usage(process, started, timeout):
    """Reap a Linux child with final process-level resource counters."""
    descriptor = os.pidfd_open(process.pid)
    try:
        with selectors.DefaultSelector() as selector:
            selector.register(descriptor, selectors.EVENT_READ)
            if not selector.select(timeout):
                raise subprocess.TimeoutExpired(process.args, timeout)
        _, status, usage = os.wait4(process.pid, 0)
    finally:
        os.close(descriptor)
    elapsed = time.monotonic() - started
    process.returncode = os.waitstatus_to_exitcode(status)
    return {
        "wall_seconds": elapsed,
        "cpu_user_seconds": usage.ru_utime,
        "cpu_system_seconds": usage.ru_stime,
        "cpu_active_cores": (usage.ru_utime + usage.ru_stime) / elapsed,
        "peak_rss_kib": usage.ru_maxrss,
        # Linux accounts these in 512-byte units. They are storage-layer
        # counters and include writes that may still be pending writeback.
        "storage_read_bytes": usage.ru_inblock * 512,
        "storage_write_bytes": usage.ru_oublock * 512,
    }


def run(command, log_path, timeout=120, attempts=1, process_usage=None):
    with log_path.open("w", encoding="utf-8") as log:
        print(shlex.join(map(str, command)), file=log, flush=True)
        start = time.monotonic()
        for attempt in range(attempts):
            if attempt:
                print(f"Retrying source download after attempt {attempt}", file=log, flush=True)
                time.sleep(2 ** (attempt - 1))
            if process_usage is None:
                code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=timeout).returncode
            else:
                started = time.monotonic()
                with subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT) as process:
                    try:
                        process_usage.update(wait_with_usage(process, started, timeout))
                    finally:
                        if process.returncode is None:
                            process.kill()
                    code = process.returncode
            if code == 0:
                break
        elapsed = time.monotonic() - start
    output = log_path.read_text(encoding="utf-8", errors="replace")
    if code or VALIDATION_ERROR.search(output):
        raise RuntimeError(f"Command failed in {log_path}\n{output}")
    return output, elapsed


def renderer_metrics(text):
    profiles = re.findall(r"^Profile: (.*)$", text, re.MULTILINE)
    profile = dict(re.findall(r"(\w+)=([\d.e+-]+)", profiles[-1])) if profiles else {}
    device = re.search(r"^Vulkan device (.*)$", text, re.MULTILINE)
    workers = re.search(r"^Preparation workers: (\d+)$", text, re.MULTILINE)
    peaks = list(MANAGED_PEAKS.finditer(text))
    managed = {name: int(value) for name, value in peaks[-1].groupdict().items() if value is not None} if peaks else {}
    return {
        "relief_events_seconds": {label: float(elapsed) for label, elapsed in RELIEF_EVENT.findall(text)},
        "renderer": profile,
        "vulkan_device": device[1] if device else None,
        "preparation_workers_effective": int(workers[1]) if workers else None,
        "managed_memory": managed,
    }


def capture(binary, case, phase, cache, output, frames=12, measure_resources=False, *,
            size=(WIDTH, HEIGHT), tilt=TILT, rotation=0, cells=(), providers=None, snapshot=True, prepare_jobs=2,
            light=None):
    width, height = size
    chart_args = [item for cell in cells for item in ("--cell", cell)] if cells else ["--basemap-only"]
    provider_args = [] if providers is None else ["--relief-providers", providers]
    light_args = [] if light is None else ["--relief-light-azimuth", str(light)]
    tag = f"{case.name}-{phase}"
    log = output / "logs" / f"{tag}.log"
    image = output / "images" / f"{tag}.png"
    image_args = ["--snapshot", image] if snapshot else []
    process_usage = {} if measure_resources else None
    text, time_seconds = run(
        [binary, "--offline", *chart_args, *provider_args, *light_args,
         "--cache-dir", cache, case.view_argument(), "--size", f"{width}x{height}",
         "--tilt", str(tilt), "--rotation", str(rotation), "--prefetch-nm", "0",
         "--prepare-jobs", str(prepare_jobs), "--profile", "--frames", str(frames), *image_args],
        log, process_usage=process_usage,
    )
    if cells and not re.search(r"^Ready with [1-9][0-9]* ENC cell\(s\)", text, re.MULTILINE):
        raise RuntimeError(f"Capture did not load an ENC cell: {log}")
    if f"Presented {frames} frame(s)" not in text:
        raise RuntimeError(f"Capture did not present {frames} frames: {log}")
    report = renderer_metrics(text)
    report["wall_seconds"] = time_seconds
    if snapshot:
        if "Saved Vulkan snapshot" not in text:
            raise RuntimeError(f"Capture did not save a snapshot: {log}")
        with image.open("rb") as stream:
            header = stream.read(24)
            stream.seek(0)
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if (header[:16] != b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR" or
                struct.unpack(">II", header[16:]) != size):
            raise RuntimeError(f"Invalid Vulkan screenshot {image}")
        report.update(image=str(image.relative_to(output)), sha256=digest)
    if measure_resources:
        report["process"] = process_usage
    print(tag, f"{time_seconds:.3f} s", report["relief_events_seconds"], flush=True)
    return report


def stress_viewport(binary, case, cache, log_path, frame_dir=None, measure_resources=False, *,
                    budget=None, tours=0, size=(WIDTH, HEIGHT), trace_path=None, prepare_jobs=2):
    cpu, gpu = budget if budget is not None else (96, 64)
    command = [binary, "--offline", "--basemap-only", "--cache-dir", cache, case.view_argument(),
               "--size", f"{size[0]}x{size[1]}", "--tilt", "55", "--profile", "--prefetch-nm", "50",
               "--prepare-jobs", str(prepare_jobs), "--managed-cpu-mib", str(cpu), "--gpu-memory-mib", str(gpu),
               "--chart-cache-mib", "16", "--gpu-cache-mib", "16"]
    if budget is not None:
        command += ["--prepare-memory-mib", str(min(32, cpu // 4)), "--msaa", "1"]
    samples = []

    def xdotool(*arguments):
        return subprocess.run(["xdotool", *arguments], capture_output=True, text=True, check=True, timeout=12).stdout

    def capture_window(window, frame, phase):
        from PIL import ImageGrab

        fields = dict(line.split("=", 1) for line in xdotool("getwindowgeometry", "--shell", window).splitlines())
        x, y, width, height = (int(fields[name]) for name in ("X", "Y", "WIDTH", "HEIGHT"))
        filename = f"{frame:02d}-{phase.replace(' ', '-')}.png"
        ImageGrab.grab((x, y, x + width, y + height), xdisplay=os.environ["DISPLAY"]).save(frame_dir / filename)

    if frame_dir is not None:
        frame_dir.mkdir(parents=True, exist_ok=False)
    with log_path.open("w", encoding="utf-8") as log:
        print(shlex.join(map(str, command)), file=log, flush=True)
        started = time.monotonic()
        # Match English status fields on both the baseline and current viewer.
        environment = dict(os.environ, LC_ALL="C.UTF-8", BBN_STATUS_TRACE="1")
        if trace_path:
            environment["BBN_TERRAIN_TRACE"] = str(trace_path)
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=environment)

        def trace():
            return log_path.read_text(encoding="utf-8", errors="replace")

        def wait_for(predicate, description):
            deadline = time.monotonic() + 12
            while not predicate():
                if process.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError(f"Interactive test did not reach {description}: {log_path}")
                time.sleep(0.05)

        try:
            window = xdotool("search", "--sync", "--limit", "1", "--onlyvisible", "--all",
                             "--pid", str(process.pid), "--name", "^BBN Chartplotter").strip()
            xdotool("windowfocus", "--sync", window)
            captured = 0

            def checkpoint(tilt, relief, phase):
                nonlocal captured

                def at_expected_view():
                    latest = trace().rpartition("Viewer status | ")[2]
                    fields = latest.partition("\n")[0].split(" | ")
                    active = "Worldwide draft relief" in fields or "Shaded relief" in fields
                    return f"Tilt {tilt}°" in fields and active == relief

                wait_for(at_expected_view, f"{phase} at {tilt}°")
                # The status trace confirms a presented camera. F9's report
                # follows a successful draw before we queue more input.
                marker = "\nNative visibility at "
                previous_frames = trace().count(marker)
                xdotool("key", "--delay", "0", "F9")
                wait_for(lambda: trace().count(marker) > previous_frames, f"a rendered frame at {tilt}°")
                if measure_resources and tours:
                    def resource_sample():
                        block = trace().rsplit(marker, 1)[-1]
                        return re.search(r"CPU (\d+)/\d+, preparation (\d+)/\d+, Vulkan (\d+)/\d+.*?"
                                         r"\| process RSS (\d+) KiB.*?\nReservations (\d+) pending, "
                                         r"(\d+) rejected, (\d+) cancelled \| eviction (\d+) completed", block)

                    wait_for(resource_sample, f"resource statistics at {phase}")
                    sample = resource_sample()
                    fields = ("cpu_kib", "temporary_kib", "vulkan_kib", "rss_kib", "pending", "rejected",
                              "cancelled", "evictions")
                    samples.append({"phase": phase, **dict(zip(fields, map(int, sample.groups())))})
                print(f"Viewport stress presented {phase} at {tilt}°", flush=True)
                if frame_dir is not None:
                    capture_window(window, captured, phase)
                    captured += 1

            checkpoint(55, False, "initial flat view")
            xdotool("key", "--delay", "0", "w", "w")
            checkpoint(65, True, "initial relief view")
            wait_for(lambda: "Relief draft first frame after" in trace(), "a presented draft terrain frame")
            if frame_dir is not None:
                for phase, keys in (("active pan", ("Right", "Right", "Up")),
                                    ("active zoom and rotation", ("equal", "q")),
                                    ("active tilt", ("w", "w")),
                                    ("active return", ("s", "s", "minus", "e", "Left", "Left", "Down"))):
                    xdotool("key", "--delay", "0", *keys)
                    checkpoint(75 if phase == "active tilt" else 65, True, phase)
            for cycle in range(1, 11):
                xdotool("key", "--delay", "0", "Right", "Right", "Up", "equal", "equal", "q",
                        "w", "w", "s", "s", "s", "s")
                checkpoint(55, False, f"cycle {cycle} relief exit")
                xdotool("key", "--delay", "0", "Left", "Down", "minus", "minus", "e", "w", "w")
                checkpoint(65, True, f"cycle {cycle} relief re-entry")
            for tour in range(1, tours + 1):
                for name, horizontal, vertical in (("west", ("Left",) * 9, ("Up",)),
                                                    ("east", ("Right",) * 9, ("Up",)),
                                                    ("southwest", ("Left",) * 5, ("Down",) * 2)):
                    xdotool("key", "--delay", "0", "Home", "w", "w", *("minus",) * 10,
                            *horizontal, *vertical, *("equal",) * 10)
                    checkpoint(65, True, f"tour {tour} {name} regional view")
                xdotool("key", "--delay", "0", "Home", "w", "w")
                checkpoint(65, True, f"tour {tour} home regional view")
            closing = time.monotonic()
            xdotool("key", "--delay", "0", "Right", "equal", "Escape")
            usage = wait_with_usage(process, started, 15) if measure_resources else None
            if (process.returncode if measure_resources else process.wait(timeout=15)) != 0:
                raise RuntimeError(f"Chartplotter failed to shut down during terrain stress: {log_path}")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    trace = log_path.read_text(encoding="utf-8")
    if VALIDATION_ERROR.search(trace) or "Profile: frames=" not in trace:
        raise RuntimeError(f"Interactive viewport stress failed: {log_path}\n{trace}")
    if measure_resources:
        report = {**renderer_metrics(trace), "process": usage, "close_seconds": time.monotonic() - closing}
        if tours:
            report.update(tours=tours, resource_samples=samples)
        if trace_path and trace_path.is_file():
            trace_data = json.loads(trace_path.read_text(encoding="utf-8"))
            draws = [event["args"]["value"] for event in trace_data["traceEvents"]
                     if event["name"] == "terrain_frame_presented"]
            first = next((index for index, count in enumerate(draws) if count), len(draws))
            report["frame_coverage"] = {"active_frames": len(draws), "frames_before_first_terrain": first,
                                        "empty_after_first_terrain": draws[first:].count(0),
                                        "trace_events_dropped": trace_data["droppedEvents"]}
        return report


def replay_contact_sheet(directory):
    from PIL import Image, ImageDraw

    frames = sorted(directory.glob("[0-9]*-*.png"), key=lambda path: int(path.name.split("-", 1)[0]))
    width, height, columns = 320, 224, 4
    rows = (len(frames) + columns - 1) // columns
    sheet = Image.new("RGB", (width * columns, height * rows), (20, 24, 28))
    labels = ImageDraw.Draw(sheet)
    for index, frame in enumerate(frames):
        x, y = index % columns * width, index // columns * height
        with Image.open(frame) as source:
            source.thumbnail((width, height - 24), Image.Resampling.LANCZOS)
            sheet.paste(source, (x, y))
        labels.text((x + 7, y + height - 18), frame.stem.replace("-", " "), fill="white")
    sheet.save(directory / "contact-sheet.png")


def check_shading(title, image, probe, *, min_delta, expect_flat=False):
    from PIL import ImageChops

    # Rotating a directional light around the vertical leaves a flat plane
    # unchanged. Check the actual framebuffer, including opaque ENC fills.
    difference = ImageChops.difference(image.convert("L"), probe.convert("L"))
    fraction = sum(difference.histogram()[min_delta:]) / (image.width * image.height)
    if expect_flat and fraction >= 0.05:
        raise RuntimeError(f"{title} shows directional shading on a flat bed ({fraction:.2%})")
    if not expect_flat and fraction < 0.05:
        raise RuntimeError(f"{title} has too little visible terrain shading ({fraction:.2%})")
    return fraction


def verify_refinement(case, captures):
    draft = captures["draft"]
    if "draft first frame" not in draft["relief_events_seconds"]:
        raise RuntimeError(f"{case.name}: world fallback was not presented")
    for phase in ("partial", "refined", "warm"):
        if phase in captures and "detail first frame" not in captures[phase]["relief_events_seconds"]:
            raise RuntimeError(f"{case.name}: {phase} detailed relief was not presented")
    # Current main already displays the bundled global terrain. An identical
    # PR capture is valid unless the comparison binary lacked draft relief.
    baseline = captures.get("baseline")
    if (baseline and "draft first frame" not in baseline["relief_events_seconds"]
            and baseline["sha256"] == draft["sha256"]):
        raise RuntimeError(f"{case.name}: draft relief did not change the flat baseline image")
    if "refined" in captures and captures["refined"]["sha256"] == draft["sha256"]:
        raise RuntimeError(f"{case.name}: drafted and refined images agree")
    if "warm" in captures and captures["refined"]["sha256"] != captures["warm"]["sha256"]:
        raise RuntimeError(f"{case.name}: warm restart rendered different relief")


def terrain_payload_rows(path, check_rewrites=False):
    keys = ("generation", "zoom", "x", "y")
    payload = ("error", "source", "version", "datum", "resolution", "uncertainty",
               "datum_status", "effective_resolution")
    if check_rewrites:
        payload += ("id", "revision")
    with closing(sqlite3.connect(f"{path.resolve().as_uri()}?mode=ro", uri=True)) as connection:
        available = {row[1] for row in connection.execute("PRAGMA table_info(terrain_tiles)")}
        columns = keys + tuple(column for column in payload if column in available)
        selected = ", ".join(columns)
        rows = connection.execute(f"SELECT {selected}, samples FROM terrain_tiles ORDER BY generation, zoom, x, y")
        return {row[:len(keys)]: (row[len(keys):-1], hashlib.sha256(row[-1]).digest()) for row in rows}


def terrain_payload_fingerprint(path):
    # Cache usage metadata, row IDs and WAL layout may change across prepared caches.
    digest = hashlib.sha256()
    for key, (metadata, samples_digest) in terrain_payload_rows(path).items():
        digest.update(json.dumps((*key, *metadata), separators=(",", ":")).encode("utf-8"))
        digest.update(samples_digest)
    return digest.hexdigest()


def prepared_terrain_rows(cache):
    stores = sorted(cache.glob("normalized-terrain-v*/world.sqlite3"))
    return terrain_payload_rows(stores[0], check_rewrites=True) if len(stores) == 1 else {}


def added_prepared_terrain(case, before, after):
    if not before:
        raise RuntimeError(f"{case.name}: refined render did not prepare any terrain tiles")
    changed = sorted(key for key, row in before.items() if after.get(key) != row)
    if changed:
        raise RuntimeError(f"{case.name}: warm restart removed, changed, or rewrote prepared terrain: {changed}")
    return sorted(after.keys() - before.keys())


def verify_hawaii_surface(path):
    from PIL import Image

    with Image.open(path) as image:
        rgb = image.convert("RGB")
    island = 0
    water_shades = set()
    for red, green, blue in rgb.getdata():
        if red >= blue + 25 and green >= blue + 10:
            island += 1
        elif blue >= red + 12:
            water_shades.add((red + green + blue) // 3)
    # This fixed day-palette camera contains the Big Island and adjacent
    # shaded bathymetry. A draw reported as visible can still be a flat tile.
    if island < rgb.width * rgb.height * 0.015 or len(water_shades) < 24:
        raise RuntimeError(f"Hawaii draft did not show both island terrain and shaded water in {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plotter", type=Path)
    parser.add_argument("output", type=Path, help="new output directory")
    parser.add_argument("--baseline", type=Path, help="optional comparison revision of chartplotter")
    parser.add_argument("--world-grid", type=Path,
                        default=BUNDLED_GRID,
                        help="GEBCO NetCDF to import (default: bundled coarse grid)")
    parser.add_argument("--regional-cache", type=Path, help="reuse existing ETOPO crops for matched offline captures")
    parser.add_argument("--all-geographies", action="store_true", help="also render the extended draft views")
    parser.add_argument("--stress", action="store_true", help="exercise live viewport changes using X11 and xdotool")
    args = parser.parse_args()
    binary = args.plotter.resolve(strict=True)
    baseline = args.baseline.resolve(strict=True) if args.baseline else None
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    for directory in ("images", "logs"):
        (output / directory).mkdir()
    samples = {}
    with tempfile.TemporaryDirectory(prefix="bbn-world-relief-") as working:
        work = Path(working)
        world = work / "world"
        # Use the same pinned draft on every runner, even when the live
        # GEBCO subset service is unavailable.
        _, elapsed = run([binary, "--cache-dir", world, "--import-relief-world", args.world_grid.resolve(strict=True)],
                         output / "logs/world-install.log")
        status, _ = run([binary, "--offline", "--cache-dir", world, "--relief-cache-status"],
                        output / "logs/world-status.log")
        for case in CASES + (MORE_CASES if args.all_geographies else ()):
            cache = work / case.name
            shutil.copytree(world, cache)
            captures = {}
            if baseline and case in CASES:
                captures["baseline"] = capture(baseline, case, "baseline", work / "baseline", output)
            draft = captures["draft"] = capture(binary, case, "draft", cache, output, light=LIGHT)
            if case in CASES:
                from PIL import Image

                probe = captures["opposite-light"] = capture(binary, case, "opposite-light", cache, output,
                                                             light=PROBE_LIGHT)
                if "draft first frame" not in probe["relief_events_seconds"]:
                    raise RuntimeError(f"{case.name}: missing relief during the lighting check")
                # The bundled grid gives the 3x3 knots around this close-up
                # of New York Harbor identical heights (-21 m). Adjacent
                # hills must not shade the flat bed. Test the real slopes
                # at the same camera once the ETOPO detail is present.
                flat = case.name == "new-york" and args.world_grid.resolve() == BUNDLED_GRID
                with Image.open(output / draft["image"]) as image, Image.open(output / probe["image"]) as other:
                    draft["shaded_fraction"] = check_shading(case.name, image, other, min_delta=2, expect_flat=flat)
            if case.name == "hawaii":
                verify_hawaii_surface(output / captures["draft"]["image"])
            downloads = []
            if case in CASES:
                first_tile, *rest = case.sample_tiles()
                downloads.append(fetch_tile(case, *first_tile, cache, args.regional_cache))
                captures["partial"] = capture(binary, case, "partial", cache, output)
                with ThreadPoolExecutor(max_workers=3) as workers:
                    for tile in workers.map(lambda coordinate: fetch_tile(case, *coordinate, cache, args.regional_cache), rest):
                        downloads.append(tile)
                refined = captures["refined"] = capture(binary, case, "refined", cache, output, light=LIGHT)
                before = prepared_terrain_rows(cache)
                captures["warm"] = capture(binary, case, "warm", cache, output)
                after = prepared_terrain_rows(cache)
                added = added_prepared_terrain(case, before, after)
                if added:
                    # Asynchronous source discovery can request extra tiles while a prepared view opens.
                    # Verify those tiles are retained and the same view can reopen without further writes.
                    print(f"{case.name}: warm restart encountered additional tile generations: {added}", flush=True)
                    captures["warm-reuse"] = capture(binary, case, "warm-reuse", cache, output)
                    if after != prepared_terrain_rows(cache):
                        raise RuntimeError(f"{case.name}: prepared tiles changed on a second warm restart")
                    if captures["warm-reuse"]["sha256"] != captures["warm"]["sha256"]:
                        raise RuntimeError(f"{case.name}: a second warm restart rendered different relief")
                probe = captures["refined-opposite"] = capture(binary, case, "refined-opposite", cache, output,
                                                               light=PROBE_LIGHT)
                if "detail first frame" not in probe["relief_events_seconds"]:
                    raise RuntimeError(f"{case.name}: missing detailed relief during the lighting check")
                with Image.open(output / refined["image"]) as image, Image.open(output / probe["image"]) as other:
                    refined["shaded_fraction"] = check_shading(f"{case.name} detail", image, other, min_delta=2)
                if case.name == "hawaii":
                    broken = work / "corrupt-cache"
                    shutil.copytree(world, broken)
                    corrupt = raw_tile(case, *first_tile, broken)
                    corrupt.parent.mkdir(parents=True)
                    corrupt.write_bytes(b"CDF\x01invalid")
                    recovery = capture(binary, case, "corrupt-cache", broken, output)
                    if recovery["sha256"] != captures["draft"]["sha256"]:
                        raise RuntimeError("An invalid local elevation tile changed the draft fallback")
                    captures["corrupt-cache"] = recovery
                    if args.stress:
                        frames = output / "replay"
                        stress_viewport(binary, case, cache, output / "logs/hawaii-viewport-stress.log", frames)
                        replay_contact_sheet(frames)
            verify_refinement(case, captures)
            samples[case.name] = {"view_wgs84": case.view(), "downloads": downloads, "captures": captures}
    manifest = {"size": [WIDTH, HEIGHT], "tilt": TILT, "world_install_seconds": elapsed,
                "world_status": status.splitlines(), "scenarios": samples}
    (output / "metrics.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    rows = ["| Location | Baseline | Draft | Partial | Refined | Restart |",
            "| --- | --- | --- | --- | --- | --- |"]
    for name, sample in samples.items():
        cells = [f"[image]({sample['captures'][phase]['image']})" if phase in sample["captures"] else "—"
                 for phase in ("baseline", "draft", "partial", "refined", "warm")]
        rows.append("| " + " | ".join([name, *cells]) + " |")
    (output / "summary.md").write_text(
        "## Worldwide relief visual comparisons\n\n"
        "The offline captures use the same Vulkan camera. Reversed light checks both draft and detailed slopes "
        "and verifies that the flat New York Harbor draft stays evenly lit. "
        "Partial adds one cached ETOPO subset. "
        "Refined adds three adjacent subsets. Restart reopens the resulting cache.\n\n"
        + "\n".join(rows) + "\n"
        + ("\n[Hawaii viewport replay contact sheet](replay/contact-sheet.png)\n" if args.stress else ""),
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()
