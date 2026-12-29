"""Offline NOAA pack regression with the viewer's margins for a 28 ft sailboat."""
import argparse
import csv
import json
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET

from routing_regions import dimensions


def passage(binary, packs, folder, name, start, end, profile):
    gpx = folder / (name + ".gpx")
    vessel = ["--vessel-profile", profile] if profile else [
        *dimensions("haverstraw-sound"), "--minimum-ukc", ".5", "--minimum-overhead-clearance", "1",
        "--minimum-lateral-clearance", "2", "--position-uncertainty", "5", "--chart-position-uncertainty", "5",
        "--depth-uncertainty", ".2", "--height-uncertainty", ".2", "--squat-allowance", ".1",
        "--motion-allowance", ".2", "--minimum-turning-radius", "0"]

    def run(suffix, *args):
        report = folder / (name + suffix + ".json")
        with report.with_suffix(".log").open("w") as log:
            result = subprocess.run([binary, *args, "--offline", "--packs-dir", packs,
                                     "--routing-data", "installedOnly", "--cache-dir", folder / "cache",
                                     *vessel, "--route-report", report], stdout=log, stderr=subprocess.STDOUT)
        if result.returncode not in (0, 3):
            raise RuntimeError(f"{name} failed, see {log.name}")
        data = json.loads(report.read_text())
        if data["validated"] != (result.returncode == 0):
            raise RuntimeError(f"{name} inconsistent report")
        return data

    plan = run("", "--route-from", start, "--route-to", end, "--route-export", gpx)
    elapsed = plan["statistics"]["calculationMilliseconds"]
    if not plan["validated"]:
        if gpx.exists():
            raise RuntimeError(f"{name} exported an unchecked path")
        issue = next(iter(plan.get("issues", [])), {})
        print(name, elapsed, "ms, rejected", issue.get("cell"), issue.get("class"), issue.get("reason"), flush=True)
        return False

    checked = run("-reload", "--validate-route", gpx)
    route = ET.parse(gpx).getroot().find("{http://www.topografix.com/GPX/1/1}rte")
    points = [[float(p.get("lon")), float(p.get("lat"))] for p in route.findall("{*}rtept")]
    if not checked["validated"] or not points == plan["lonLat"] == checked["lonLat"]:
        raise RuntimeError(f"{name} exported path failed independent validation")
    if [points[0], points[-1]] != [list(map(float, s.split(","))) for s in (start, end)]:
        raise RuntimeError(f"{name} moved an endpoint")
    candidate = checked["candidates"][0]
    if not checked.get("sources") or any(s["producer"] != "550" for s in checked["sources"]):
        raise RuntimeError(f"{name} expected NOAA chart evidence")
    description = route.findtext("{*}desc", "")
    for caution in candidate.get("advisories", []):
        if any(caution.get(k, "") not in description for k in ("cell", "name", "reason", "note")):
            raise RuntimeError(f"{name} missing chart caution in GPX")
    if name.startswith("haverstraw-sound"):
        # Both main spans of the Governor Mario M. Cuomo Bridge in US5NYCIH.
        main = {"0226165C4E2E214E", "02260B2DD83D1C7B"}
        if not profile and not main.issubset({c["feature"] for c in candidate.get("crossings", [])
                                               if c["heightMeters"] >= 42.3}):
            raise RuntimeError(f"{name} missed the main opening of the Cuomo Bridge")
        if min(lat for _, lat in points) >= 40.71 or not candidate.get("crossings"):
            raise RuntimeError(f"{name} missing the detour around the Battery or overhead crossings")
        if not profile and (min(leg["depthMeters"] for leg in candidate["legs"]) < 2.3716 or
                            min(c["heightMeters"] for c in candidate["crossings"]) < 13.592):
            raise RuntimeError(f"{name} failed the vessel clearance checks")
        if name == "haverstraw-sound":
            if not any(a["reason"] == "No-discharge zone" and a.get("leg") == 0 for a in candidate["advisories"]):
                raise RuntimeError("Missing departure no-discharge advisory")
            if any(a.get("feature") == "0226091CB3871551" for a in candidate["advisories"]) and \
                    "Strong tidal currents" not in description:
                raise RuntimeError("Missing the Hell Gate caution text")
    print(name, elapsed, "ms, validated", round(plan["distanceNM"], 2), "NM,", len(points), "points", flush=True)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("packs", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--vessel-profile")
    parser.add_argument("--region", action="append", help="Additional NOAA case in routing_regions.csv")
    args = parser.parse_args()
    args.output.mkdir()
    regions = {"haverstraw-sound", *(args.region or [])}
    with Path(__file__).with_name("routing_regions.csv").open() as cases:
        rows = {r["region"]: r for r in csv.DictReader(cases) if r["provider"] == "noaa"}
    if regions - rows.keys():
        parser.error("Unknown NOAA region")
    failed = []
    for name in sorted(regions):
        row = rows[name]
        start, end = [row[p + "_lon"] + "," + row[p + "_lat"] for p in ("from", "to")]
        for direction, a, b in [(name, start, end), (name + "-return", end, start)]:
            if not passage(args.binary.resolve(), args.packs, args.output, direction, a, b, args.vessel_profile):
                failed.append(direction)
    if failed:
        raise SystemExit("Review rejected passages in the reports: " + ", ".join(failed))


if __name__ == "__main__":
    main()
