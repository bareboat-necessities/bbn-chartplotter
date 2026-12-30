"""Offline NOAA pack regression with the viewer's margins for a 28 ft sailboat."""
import argparse
import csv
import json
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET

from routing_regions import dimensions


def passage(binary, packs, folder, name, start, end, profile, cross_track=None):
    gpx = folder / (name + ".gpx")
    vessel = ["--vessel-profile", profile] if profile else [
        *dimensions("haverstraw-sound"), "--minimum-ukc", ".5", "--minimum-overhead-clearance", "1",
        "--minimum-lateral-clearance", "2", "--position-uncertainty", "5", "--chart-position-uncertainty", "5",
        "--depth-uncertainty", ".2", "--height-uncertainty", ".2", "--squat-allowance", ".1",
        "--motion-allowance", ".2", "--minimum-turning-radius", "0"]
    if cross_track is not None:
        vessel[vessel.index("--cross-track-limit") + 1] = str(cross_track)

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
    if name.startswith("icw-") and "recommended track" not in description:
        raise RuntimeError(f"{name} lost the NOAA recommended track note")
    if name.startswith("haverstraw-westbrook") and plan["distanceNM"] > 120:
        raise RuntimeError(f"{name} leads around Long Island instead of through the East River")
    if name.startswith("haverstraw-"):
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


def intracoastal(binary, packs, folder):
    # On NOAA RECTRC lines in US5ILMED, US5SC1CE and US5FL8CD. Check both
    # directions so the direction of the encoded curve cannot decide the route.
    for state, a, b in [
            ("nc", "-77.9923703,33.9269604", "-77.9505724,33.9674419"),
            ("sc", "-80.6507449,32.3157475", "-80.6885617,32.2733829"),
            ("fl", "-81.4849253,30.7388558", "-81.4602073,30.6846409")]:
        for suffix, start, end in [("", a, b), ("-return", b, a)]:
            if not passage(binary, packs, folder, "icw-" + state + suffix, start, end, None):
                raise RuntimeError(f"Review changed ICW evidence in {state}")
    # The width of the selected corridor matters even at the same position.
    a, b = "-81.41941734,30.233218", "-81.42130446,30.2386897"
    if passage(binary, packs, folder, "icw-wide", a, b, None):
        raise RuntimeError("Review changed channel edges in US5FL7WE")
    if not passage(binary, packs, folder, "icw-narrow", a, b, None, cross_track=3):
        raise RuntimeError("Check the channel in US5FL7WE")
    if "Project depth only" not in (folder / "icw-narrow.gpx").read_text():
        raise RuntimeError("Dredging notice missing from GPX")
    # Both points are on the ICW, over 100 NM apart. The side of the
    # departure corridor touches the flats even though its centre is wet.
    if passage(binary, packs, folder, "icw-multistate", "-77.875055,34.104938", "-81.4566366,30.4267643", None):
        raise RuntimeError("Review changed ICW survey coverage")
    blocked = json.loads((folder / "icw-multistate.json").read_text())
    first = blocked["issues"][0]
    if (blocked["statistics"]["searchRegions"] or first["cell"] != "US5NC1DI" or
            not 0 < first["featureDistanceMeters"] < first["endpointRadiusMeters"]):
        raise RuntimeError("Missed the first ICW endpoint conflict")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("packs", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--vessel-profile")
    parser.add_argument("--icw", action="store_true", help="Run the ICW cases with the reference vessel only")
    parser.add_argument("--region", action="append", help="Additional NOAA case in routing_regions.csv")
    args = parser.parse_args()
    args.output.mkdir()
    if args.icw:
        if args.vessel_profile or args.region:
            parser.error("--icw uses fixed profiles and cases")
        return intracoastal(args.binary.resolve(), args.packs, args.output)
    regions = {"haverstraw-sound", "haverstraw-westbrook", *(args.region or [])}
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
