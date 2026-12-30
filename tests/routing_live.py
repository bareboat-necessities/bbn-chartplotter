"""Explicit live acquisition and BBN rendering, separate from offline regression."""
import argparse
import csv
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import routing_regions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("caches", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("region")
    parser.add_argument("--offline", action="store_true", help="Use a previously acquired chart cache")
    parser.add_argument("--accept-noaa-enc", action="store_true",
                        help="Accept https://charts.noaa.gov/ENCs/Agreement.shtml for this run")
    args = parser.parse_args()
    cases = Path(routing_regions.__file__).with_suffix(".csv")
    with cases.open() as data:
        selected = next((r for r in csv.DictReader(data) if r["region"] == args.region), None)
    if not selected:
        parser.error("Unknown region in routing_regions.csv")
    provider = selected["provider"]
    if provider == "noaa" and not args.accept_noaa_enc:
        parser.error("Requires explicit agreement to https://charts.noaa.gov/ENCs/Agreement.shtml")
    binary = args.binary.resolve(strict=True)
    cache = args.caches.resolve() / args.region
    if args.output.exists():
        parser.error("Use a fresh report directory")
    lon = [float(selected[key+"_lon"]) for key in ("from", "to")]
    lat = [float(selected[key+"_lat"]) for key in ("from", "to")]

    def bounds(xpad, ypad):
        return ",".join(map(str, (min(lon)-xpad, min(lat)-ypad, max(lon)+xpad, max(lat)+ypad)))

    view = bounds(max(.004, abs(lon[1]-lon[0])*.3), max(.002, abs(lat[1]-lat[0])*.3))
    area = {"usace": "-90.2,38.60,-90.16,38.63",
            "haverstraw-sound": "-74.08,40.65,-73.58,41.24",
            "haverstraw-westbrook": "-74.08,40.65,-72.38,41.32",
            "elwis": "7.58,50.298,7.61,50.32"}.get(args.region, bounds(.065, .045))
    hudson = args.region.startswith("haverstraw-")
    if hudson:
        view = area
    source = [binary, "--chart-provider", provider, "--area="+area, "--cache-dir", cache,
              "--prepare-jobs", "2", "--no-relief"]
    if not args.offline:
        subprocess.run([*source, "--prepare-only"], check=True)
    overhead = "1" if hudson else ".5"
    margins = ["--minimum-ukc", ".5", "--minimum-lateral-clearance", "2",
               "--minimum-overhead-clearance", overhead, "--minimum-turning-radius", "0"]
    with tempfile.TemporaryDirectory() as directory:
        # Do not modify the user's active navigation database or plan.
        env = dict(os.environ, XDG_DATA_HOME=directory)
        subprocess.run([sys.executable, routing_regions.__file__, binary, args.caches, args.output,
                        "--region", args.region, "--ukc", ".5", "--lateral", "2",
                        "--overhead", overhead, "--turn", "0"], env=env, check=True)
        folder = args.output / args.region
        # Persist exactly the profile used by the runner for the isolated viewer.
        profile = [binary, "--validate-route", folder/"direct.gpx", "--cache-dir", cache,
                   *routing_regions.dimensions(args.region), *margins, "--save-vessel-profile", "regional",
                   "--activate-vessel-profile", "--offline", "--route-report", folder/"profile.json"]
        result = subprocess.run(profile, env=env, check=False)
        if result.returncode not in (0, 3):
            raise RuntimeError("Cannot save regional profile")
        for name in ("direct", "prepared"):
            route = folder / (name+".gpx")
            if not route.exists():
                continue
            command = [*source, "--offline", "--size", "1200x800", "--frames", "4",
                       "--view="+view, "--snapshot-route", route, "--snapshot", folder/(name+".png")]
            if not env.get("DISPLAY") and shutil.which("xvfb-run"):
                command = ["xvfb-run", "-a", *command]
            subprocess.run(command, env=env, check=True)


if __name__ == "__main__":
    main()
