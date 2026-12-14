#!/usr/bin/env python3
"""Capture tilted 3D shaded relief views of the harbors in the README."""

import argparse
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess

from PIL import Image, ImageChops, PngImagePlugin

from render_world_relief import LIGHT, PROBE_LIGHT, check_shading


SIZE = (1200, 800)
# The published close-ups isolate fine terrain without chart overlays. Also check
# ordinary tilt with the viewer's default providers, grid and chart overlays.
RELIEF_ARGS = ("--layer", "relief",
               "--relief-providers", "noaa-crm", "--relief-lod-error", "1",
               "--prefetch-nm", "0")


@dataclass(frozen=True)
class View:
    name: str
    title: str
    caption: str
    area: tuple[float, float, float, float]
    rotation: float
    tilt: float

    def arguments(self):
        return [f"--area={','.join(format(value, '.6g') for value in self.area)}",
                "--rotation", format(self.rotation, "g"), "--tilt", format(self.tilt, "g")]


# The places shown in Chart Experiment 1's README screenshots. Each view is framed
# by area so that the NOAA cells around the harbor load with it.
VIEWS = (
    View("new-york-harbor", "New York Harbor",
         "The Narrows and Lower Bay channels between Staten Island and Brooklyn.",
         (-74.07, 40.55, -73.99, 40.62), 340, 76),
    View("boston-harbor", "Boston Harbor",
         "President Roads and the harbor islands, looking out to Massachusetts Bay.",
         (-71.03, 42.30, -70.94, 42.36), 300, 76),
    View("bar-harbor", "Bar Harbor",
         "Mount Desert Island's ridges above the Porcupine Islands in Frenchman Bay.",
         (-68.24, 44.36, -68.16, 44.42), 0, 72),
    View("hudson-highlands", "Hudson Highlands",
         "The Hudson River between Storm King, West Point and Breakneck Ridge.",
         (-74.02, 41.36, -73.92, 41.44), 0, 72),
    View("albany", "Hudson River at Albany",
         "The inland river channel through the Port of Albany.",
         (-73.789, 42.603, -73.72, 42.67), 0, 72),
)


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(args, log):
    args = [str(arg) for arg in args]
    with log.open("w", encoding="utf-8") as stream:
        print(shlex.join(args), file=stream, flush=True)
        result = subprocess.run(args, stdout=stream, stderr=subprocess.STDOUT, timeout=900, check=False)
    text = log.read_text(encoding="utf-8")
    if result.returncode:
        raise RuntimeError(f"Command failed with status {result.returncode}\n{text}")
    return text


def check_png(path):
    with Image.open(path) as image:
        if image.format != "PNG" or image.size != SIZE:
            raise RuntimeError(f"{path.name} has {image.format} {image.size}, expected PNG {SIZE}")
        rgb = image.convert("RGB")
    if all(low == high for low, high in rgb.getextrema()):
        raise RuntimeError(f"{path.name} is blank")
    return rgb


def snapshot(view, viewer, output, probe=False, *, automatic=False):
    stem = view.name + ("-auto" if automatic else "") + ("-opposite-light" if probe else "")
    settings = ("--prefetch-nm", "0") if automatic else RELIEF_ARGS
    raw = output / "logs" / f"{stem}-snapshot.png"
    log_path = output / "logs" / f"{stem}-vulkan.log"
    command = [*viewer, "--portrayal", "native", "--size", f"{SIZE[0]}x{SIZE[1]}",
               "--snapshot", raw, "--profile", *settings, *view.arguments(),
               "--relief-light-azimuth", str(PROBE_LIGHT if probe else LIGHT)]
    if probe or not automatic:
        command.append("--offline")
    log = run(command, log_path)
    cells = re.search(r"^Ready with (\d+) ENC cell\(s\)", log, flags=re.MULTILINE)
    if cells is None or int(cells.group(1)) == 0 or "Saved Vulkan snapshot" not in log:
        raise RuntimeError(f"Expected ENC cells and a Vulkan snapshot in {log_path}")
    if re.search(r"Validation Error|VUID-[^ ]+|SYNC-HAZARD", log):
        raise RuntimeError(f"Vulkan validation reported a problem in {log_path}")
    for stage in ("regional contribution", "detail", "settled"):
        if f"Relief {stage} first frame after" not in log:
            raise RuntimeError(f"{view.title} missed terrain stage '{stage}' in {log_path}")
    image = check_png(raw)
    if view.name == "albany":
        # Sample two parts of the channel, including the neighbouring cell
        # beyond the southern edge of the fitted area. In the day palette
        # both terrain modes have blue-green water and warmer land.
        for region in ((380, 200, 960, 600), (335, 690, 780, 800)):
            pixels = image.crop(region)
            red, green, blue = pixels.split()
            blue_mask = ImageChops.subtract(blue, red).point(lambda value: 255 if value > 10 else 0)
            green_mask = ImageChops.subtract(green, red).point(lambda value: 255 if value > 5 else 0)
            water = ImageChops.darker(blue_mask, green_mask).histogram()[255]
            if water < 0.03 * pixels.width * pixels.height:
                raise RuntimeError(f"Hudson channel is missing within {region} in {log_path}")
    if not automatic and not re.search(r"\bannotation_rendered=0\b", log):
        raise RuntimeError(f"Chart annotations leaked into isolated relief in {log_path}")
    raw.unlink()
    return image, int(cells.group(1)), log


def capture(view, viewer, output):
    print(f"Capturing {view.title}", flush=True)
    image_path = output / "relief" / f"{view.name}.png"
    # Warm the regional and nautical caches through the usual viewer path.
    automatic, auto_cells, _ = snapshot(view, viewer, output, automatic=True)
    image, cells, log = snapshot(view, viewer, output)
    probe, probe_cells, _ = snapshot(view, viewer, output, probe=True)
    if cells != probe_cells:
        raise RuntimeError(f"{view.title} ENC coverage changed between lighting checks")
    fraction = check_shading(view.title, image, probe, min_delta=5)
    print(f"{view.title} shading check changed {fraction:.2%} of pixels", flush=True)
    opposite, opposite_cells, _ = snapshot(view, viewer, output, probe=True, automatic=True)
    if cells != auto_cells or cells != opposite_cells:
        raise RuntimeError(f"{view.title} automatic tilt changed ENC coverage")
    auto_fraction = check_shading(f"{view.title} automatic tilt", automatic, opposite, min_delta=5)
    print(f"{view.title} automatic tilt changed {auto_fraction:.2%} of pixels", flush=True)
    automatic.save(output / "logs" / f"{view.name}-auto.png")
    unavailable = sorted(set(re.findall(r"^Relief ([a-z][a-z0-9-]*): ", log, flags=re.MULTILINE)) - {"counters", "memory"})

    metadata = PngImagePlugin.PngInfo()
    metadata.add_text("Title", view.title)
    metadata.add_text("Area", ",".join(format(value, "g") for value in view.area))
    metadata.add_text("Rotation", format(view.rotation, "g"))
    metadata.add_text("Tilt", format(view.tilt, "g"))
    metadata.add_text("Source", "NOAA NCEI Coastal Relief Model, Northeast 2023, DOI 10.25921/5ZN5-KN44")
    image.save(image_path, pnginfo=metadata, optimize=True)
    return {
        "id": view.name, "title": view.title, "caption": view.caption,
        "area_lonlat": view.area, "rotation": view.rotation, "tilt": view.tilt, "image_size": SIZE,
        "enc_cells": cells, "unavailable_elevation_sources": unavailable,
        "shaded_fraction": fraction, "automatic_shaded_fraction": auto_fraction,
        "image": str(image_path.relative_to(output)), "sha256": sha256(image_path),
    }


def write_report(output, viewer, revision, views):
    manifest = {
        "revision": revision, "plotter_sha256": sha256(viewer),
        "relief_arguments": RELIEF_ARGS, "light_azimuth": LIGHT, "probe_light_azimuth": PROBE_LIGHT,
        "capture_backend": "BBN Chartplotter native Vulkan framebuffer",
        "retrieved_utc": datetime.now(timezone.utc).isoformat(),
        "relief_views": views,
    }
    (output / "relief" / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    entries = []
    for view in views:
        gap = view["unavailable_elevation_sources"]
        note = f" ({', '.join(gap)} elevation partly unavailable)" if gap else ""
        entries.append(f"- [{view['title']}]({view['image']}) · {view['shaded_fraction']:.1%} in exploration, "
                       f"{view['automatic_shaded_fraction']:.1%} in automatic tilt{note}")
    (output / "summary.md").write_text(
        "## 3D shaded relief views\n\n"
        "Each view isolates NOAA Northeast coastal relief with the nautical layer hidden. "
        "Offline checks measure how many pixels change when the light reverses, including automatic tilt with overlays.\n\n" + "\n".join(entries) + "\n",
        encoding="utf-8",
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path, help="Built chartplotter executable")
    parser.add_argument("output", type=Path, help="Empty directory for the relief views and logs")
    parser.add_argument("--cache-dir", type=Path, help="Working chart and terrain cache")
    parser.add_argument("--catalogue", type=Path, help="Local copy of the pinned S-101 portrayal catalogue")
    parser.add_argument("--revision", default=os.environ.get("GITHUB_SHA", "Unspecified"))
    args = parser.parse_args()

    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        parser.error("use an empty output directory")
    for subdirectory in ("relief", "logs"):
        (output / subdirectory).mkdir()
    viewer = args.viewer.resolve(strict=True)
    cache = (args.cache_dir or Path.home() / ".cache" / "chartplotter" / "relief-views").resolve()
    cache.mkdir(parents=True, exist_ok=True)
    command = [viewer, "--cache-dir", cache]
    if args.catalogue:
        command.extend(["--catalogue", args.catalogue.resolve(strict=True)])
    views = [capture(view, command, output) for view in VIEWS]
    write_report(output, viewer, args.revision, views)


if __name__ == "__main__":
    main()
