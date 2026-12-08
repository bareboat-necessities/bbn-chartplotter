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

from PIL import Image, PngImagePlugin


SIZE = (1200, 800)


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


def capture(view, viewer, output):
    print(f"Capturing {view.title}", flush=True)
    raw = output / "logs" / f"{view.name}-snapshot.png"
    image_path = output / "relief" / f"{view.name}.png"
    log_path = output / "logs" / f"{view.name}-vulkan.log"
    log = run([*viewer, "--portrayal", "native", "--size", f"{SIZE[0]}x{SIZE[1]}",
               "--snapshot", raw, *view.arguments()], log_path)
    cells = re.search(r"^Ready with (\d+) ENC cell\(s\)", log, flags=re.MULTILINE)
    if cells is None or int(cells.group(1)) == 0 or "Saved Vulkan snapshot" not in log:
        raise RuntimeError(f"Expected ENC cells and a Vulkan snapshot in {log_path}")
    if re.search(r"Validation Error|VUID-[^ ]+|SYNC-HAZARD", log):
        raise RuntimeError(f"Vulkan validation reported a problem in {log_path}")
    if errors := re.findall(r"^(?:Relief mesh|ENC relief [^:]+): .*$", log, flags=re.MULTILINE):
        raise RuntimeError(f"{view.title} relief preparation failed: {errors[0]}")
    # Elevation services can be briefly unavailable. The relief then falls back to
    # coarser sources, so record the gap rather than fail the view.
    unavailable = sorted(set(re.findall(r"^Relief (\w+): ", log, flags=re.MULTILINE)))

    metadata = PngImagePlugin.PngInfo()
    metadata.add_text("Title", view.title)
    metadata.add_text("Area", ",".join(format(value, "g") for value in view.area))
    metadata.add_text("Rotation", format(view.rotation, "g"))
    metadata.add_text("Tilt", format(view.tilt, "g"))
    check_png(raw).save(image_path, pnginfo=metadata, optimize=True)
    raw.unlink()
    return {
        "id": view.name, "title": view.title, "caption": view.caption,
        "area_lonlat": view.area, "rotation": view.rotation, "tilt": view.tilt, "image_size": SIZE,
        "enc_cells": int(cells.group(1)), "unavailable_elevation_sources": unavailable,
        "image": str(image_path.relative_to(output)), "sha256": sha256(image_path),
    }


def write_report(output, viewer, revision, views):
    manifest = {
        "revision": revision, "plotter_sha256": sha256(viewer),
        "capture_backend": "BBN Chartplotter native Vulkan framebuffer",
        "retrieved_utc": datetime.now(timezone.utc).isoformat(),
        "relief_views": views,
    }
    (output / "relief" / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    entries = []
    for view in views:
        gap = view["unavailable_elevation_sources"]
        note = f" ({', '.join(gap)} elevation partly unavailable)" if gap else ""
        entries.append(f"- [{view['title']}]({view['image']}){note}")
    (output / "summary.md").write_text(
        "## 3D shaded relief views\n\n"
        "Each view loads the NOAA ENC cells in its area and the elevation rasters around it, "
        "then captures the tilted Vulkan relief.\n\n" + "\n".join(entries) + "\n",
        encoding="utf-8",
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path, help="Built chartplotter executable")
    parser.add_argument("output", type=Path, help="Empty directory for the relief views and logs")
    parser.add_argument("--cache-dir", type=Path, help="Working ENC, elevation and mesh cache")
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
