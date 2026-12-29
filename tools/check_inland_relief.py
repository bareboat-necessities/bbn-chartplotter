#!/usr/bin/env python3
"""Render offline 3D views against installed v5 packs and check the day palette.

Requires Pillow, the NOAA lakes/rivers vector and relief pair, and world-3d.
Pass --baseline for a directory of earlier images from the same GPU to
compare tidal controls. Keep the PNGs for inspection of marks and shorelines.
"""

import argparse
import math
from pathlib import Path
import subprocess

from PIL import Image, ImageChops

VIEWS = {
    "Michigan": (-87.1, 43.2),
    "Superior": (-87.2, 47.8),
    "Erie": (-81, 42),
    "Huron": (-82.5, 44.7),
    "Ontario": (-77.8, 43.6),
    "Mendota": (-89.42, 43.099),
    "MilleLacs": (-93.637, 46.2),
    "Seneca": (-76.90, 42.67),
    "Torch": (-85.307, 44.95),
    "Mahoning": (-87.8535828, 43.3405331),  # wreck mooring buoy 8
    "Mack": (-84.72, 45.816),
    "Belmont": (-87.6376, 41.9433),
    "StMarysRiver": (-84.33, 46.507),  # bank at the edge of the North Basin
    "StMarysChannel": (-84.33, 46.5042),  # inside charted 3.6–5.4 m water
    "NY": (-74.040, 40.692),
    "Shilshole": (-122.407, 47.682),
}
TIDAL = ("NY", "Shilshole")


def cases():
    for name in VIEWS:
        if name in TIDAL:
            widths = (1.5, 24)
        elif name in ("Mendota", "MilleLacs", "Seneca", "Torch", "StMarysRiver", "StMarysChannel"):
            widths = (2, 25)
        else:
            widths = (0.45, 4, 36, 140)
        for km in widths:
            for tilt, rotation in ((61, 0), (76, 30), (80, 105)):
                yield name, km, tilt, rotation


def render(args, name, km, tilt, rotation, image):
    lon, lat = VIEWS[name]
    dx = km / (2 * 111.31949 * math.cos(math.radians(lat)))
    dy = km * .21 / 111.31949
    bounds = f"{lon-dx:.9f},{lat-dy:.9f},{lon+dx:.9f},{lat+dy:.9f}"
    subprocess.run([args.viewer, "--offline", "--cache-dir", args.cache,
                    "--packs-dir", args.packs, f"--view={bounds}", "--size", "800x480",
                    "--tilt", str(tilt), "--rotation", str(rotation), "--relief-mode", "auto",
                    "--prefetch-nm", "0", "--prepare-jobs", "3", "--snapshot", image],
                   check=True, timeout=240)


def check(name, km, image):
    # Day water is blue or blue-green. Sample a patch to tolerate the
    # graticule, buoy glyphs and chart text crossing an exact coordinate.
    def water(box):
        pixels = list(image.crop(box).getdata())
        return sum(b > r + 7 for r, _, b in pixels) / len(pixels)

    if name in TIDAL:
        return
    if name == "Belmont" and km == 4:
        # The foreshortened basin and its label cross the centre. Require
        # both the waterfront and open water in the surrounding frame.
        if not .15 < water((60, 40, 740, 440)) < .90:
            return "expected both Chicago waterfront and lake"
    elif name == "StMarysRiver" and km == 2:
        # Three ENC scales mark the centre as land right beside the water.
        if not .1 < water((360, 200, 440, 280)) < .9:
            return "expected the North Basin shoreline"
    elif km <= 4 or name in ("Michigan", "Superior", "Huron", "Ontario", "Erie"):
        if water((384, 224, 416, 256)) < .55:
            return "expected water at the view centre"
    if name == "Michigan" and km == 36:
        for y in (110, 330):
            if water((235, y, 565, y+35)) < .9:
                return "open lake changed material across a terrain level"
    if name == "Superior" and km == 4:
        # The deep open-water fixture has no chart symbols or islands.
        # A surface/bed interpolation fault casts tall dark triangles.
        pixels = list(image.crop((40, 50, 760, 430)).getdata())
        if sum(b < 100 for _, _, b in pixels) > len(pixels) * .002:
            return "inspect open water for height spikes"


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("viewer", type=Path)
    cli.add_argument("packs", type=Path)
    cli.add_argument("cache", type=Path)
    cli.add_argument("output", type=Path)
    cli.add_argument("--baseline", type=Path)
    cli.add_argument("--check-only", action="store_true", help="inspect a previously rendered matrix")
    args = cli.parse_args()
    args.viewer = args.viewer.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    failures = []
    for name, km, tilt, rotation in cases():
        path = args.output / f"{name}-{km:g}-{tilt}-{rotation}-auto.png"
        if not args.check_only:
            render(args, name, km, tilt, rotation, path)
        with Image.open(path) as source:
            image = source.convert("RGB")
        error = check(name, km, image)
        if name in TIDAL and args.baseline:
            with Image.open(args.baseline / path.name) as old:
                if ImageChops.difference(old.convert("RGB"), image).getbbox():
                    error = "tidal control changed"
        if error:
            failures.append(f"{path.name}  {error}")
    if failures:
        raise SystemExit("\n".join(failures))
    print(f"Checked {len(list(cases()))} offline views")


if __name__ == "__main__":
    main()
