#!/usr/bin/env python3
"""Render offline 3D views against installed v5 packs and check the day palette.

Requires Pillow, the NOAA lakes/rivers vector and relief pair, and world-3d.
Pass --baseline for a directory of earlier images from the same GPU to
compare tidal controls. Run --harbors with the OSEA North Sea chart, once
with world-3d alone and again with the regional relief installed. Keep the PNGs for inspection of marks and shorelines.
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
HARBORS = {
    "CuxDeep": (8.7105, 53.8703),  # Cuxhaven, 5 to 7 m
    "BrunsPort": (9.138, 53.89),  # Brunsbüttel, 12 to 15 m
    "HelgoHarbor": (7.894, 54.1744),  # Helgoland, 5 to 10 m
    "KielChannel": (10.171, 54.375),  # Kiel, 10 to 15 m
}
TIDAL = ("NY", "Shilshole")


def cases(harbors):
    if harbors:
        for name in HARBORS:
            yield name, .65, 72, 27
            for km in (.45, 2.5, 6):
                for tilt, rotation in ((61, 0), (76, 30), (80, 105)):
                    yield name, km, tilt, rotation
        return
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
    lon, lat = (HARBORS if args.harbors else VIEWS)[name]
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
    if name in HARBORS:
        if km == .65:
            if water((384, 224, 416, 256)) < .55:
                return "charted channel or basin filled with land"
            # At these cameras the quays and channel walls cast dark relief.
            pixels = list(image.crop((40, 40, 760, 440)).getdata())
            if sum(r + 7 < b < 140 for r, _, b in pixels) < .05 * len(pixels):
                return "check chart depth replay, no visible channel relief"
        elif water((40, 40, 760, 440)) < .08:
            return "harbor disappeared during zoom or rotation"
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
    elif name == "StMarysChannel" and km == 2:
        # Less than 23 m from the charted quay. Require water at the
        # actual target as well as a wet channel across the larger patch.
        if water((397, 237, 404, 244)) < .50 or water((360, 200, 440, 280)) < .55:
            return "the channel at the North Basin quay has closed"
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
    cli.add_argument("--harbors", action="store_true", help="run the German coastal harbor matrix")
    args = cli.parse_args()
    if args.baseline and args.baseline.resolve() == args.output.resolve():
        cli.error("choose an output directory separate from the baseline")
    args.viewer = args.viewer.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    failures = []
    for name, km, tilt, rotation in cases(args.harbors):
        path = args.output / f"{name}-{km:g}-{tilt}-{rotation}-auto.png"
        if not args.check_only:
            render(args, name, km, tilt, rotation, path)
        with Image.open(path) as source:
            image = source.convert("RGB")
        error = check(name, km, image)
        if name in TIDAL and args.baseline:
            with Image.open(args.baseline / path.name) as source:
                old = source.convert("RGB")
            diff = ImageChops.difference(old, image)
            if name == "Shilshole" and km == 24 and rotation in (0, 30):
                # The east side includes Lake Washington and Sammamish.
                # Check the sound exactly and forbid losing water anywhere.
                diff = diff.crop((0, 0, 410, 480))
                if any(b > r + 7 and rr > bb + 7
                       for (r, _, b), (rr, _, bb) in zip(old.getdata(), image.getdata())):
                    error = "water became land in Puget Sound or nearby lakes"
            if diff.getbbox():
                error = "tidal control changed"
        if error:
            failures.append(f"{path.name}  {error}")
    if failures:
        raise SystemExit("\n".join(failures))
    print(f"Checked {len(list(cases(args.harbors)))} offline views")


if __name__ == "__main__":
    main()
