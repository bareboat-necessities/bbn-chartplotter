"""Offline regional probes. Inputs are candidate endpoints, never expected safe tracks."""
import argparse
import csv
import json
import math
from pathlib import Path
import shutil
import subprocess


def dimensions(region):
    if region.startswith("haverstraw-"):
        return ["--vessel-length", "8.5344", "--vessel-beam", "2.7432", "--vessel-draft", "1.3716",
                "--vessel-air-draft", "12.192", "--cross-track-limit", "10"]
    return ["--vessel-length", "10", "--vessel-beam", "3", "--vessel-draft", "1", "--vessel-air-draft", "3"]


def run(binary, folder, cache, name, arguments, report=False):
    timing = folder / (name + ".time")
    command = [shutil.which("time"), "-q", "-o", timing, "-f", "%e %U %S %M",
               binary, *arguments, "--cache-dir", cache, "--offline"]
    output = folder / (name + ".json")
    if report:
        command.extend(["--route-report", output])
    with (folder / (name + ".log")).open("w") as log:
        proc = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=False)
    if proc.returncode != 0 and (proc.returncode != 3 or not report):
        raise RuntimeError(f"{name} exited {proc.returncode} in {folder}")
    wall, user, system, rss = timing.read_text().split()
    row = dict(wall_s=float(wall), cpu_s=float(user)+float(system), rss_KiB=int(rss))
    if report:
        data = json.loads(output.read_text())
        if data["validated"] != (proc.returncode == 0):
            raise ValueError("Inconsistent validation report")
        row.update(data["statistics"])
        row.update(validated=data["validated"], status=data["status"],
                   distanceNM=data.get("distanceNM"), depth_m=data.get("minimumWaterDepthMeters"),
                   sketch_points=len(data.get("unverifiedSketchLonLat", [])),
                   points=len(data.get("lonLat", [])), alternatives=len(data.get("candidates", [])),
                   cells=[(s["cell"], s["edition"], s["update"]) for s in data.get("sources", [])],
                   issues=data.get("issues", []))
        if row["validated"]:
            best = data["candidates"][0]
            row["overhead_m"] = min((leg["minimumOverheadMeters"] for leg in best["legs"]
                                     if "minimumOverheadMeters" in leg), default=None)
            row["crossings"] = len(best.get("crossings", []))
    return row


def probe(args, record, folder):
    cache = args.caches / record["region"]
    if not (cache / "features.sqlite").is_file():
        return {"state": "no local feature database"}
    folder.mkdir()
    endpoints = []
    for prefix in ("from", "to"):
        lon, lat = (float(record[prefix+"_"+axis]) for axis in ("lon", "lat"))
        if not (math.isfinite(lon) and abs(lon) <= 180 and abs(lat) <= 90):
            raise ValueError("Invalid test coordinates")
        endpoints.append((lon, lat))
    direct = folder / "direct.gpx"
    direct.write_text('<gpx version="1.1" creator="BBN test"><rte>' +
                      ''.join(f'<rtept lon="{lon}" lat="{lat}"/>' for lon, lat in endpoints) +
                      '</rte></gpx>')
    vessel = [*dimensions(record["region"]), "--minimum-ukc", str(args.ukc),
              "--minimum-overhead-clearance", str(args.overhead),
              "--minimum-lateral-clearance", str(args.lateral),
              "--minimum-turning-radius", str(args.turn), "--routing-data", "localCacheOnly"]
    results = {"case": record, "vessel": vessel}
    def execute(name, command, report=True):
        results[name] = run(args.binary, folder, cache, name, command, report)
        return results[name]

    execute("direct", ["--validate-route", direct, *vessel])
    for phase in ("initial", "prepared", "repeat"):
        if phase == "prepared":
            execute("prepare", ["--prepare-routing-cached"], False)
            execute("verify", ["--verify-routing"], False)
            results["index"] = json.loads((folder / "verify.log").read_text())
        output = folder / (phase + ".gpx")
        alternatives = "1" if record["region"].startswith("haverstraw-") else "3"
        route = execute(phase, ["--route-from", "{},{}".format(*endpoints[0]),
                                "--route-to", "{},{}".format(*endpoints[1]),
                                "--route-alternatives", alternatives, "--route-export", output, *vessel])
        if route["validated"]:
            checked = execute(phase+"-reload", ["--validate-route", output, *vessel])
            if not checked["validated"]:
                raise RuntimeError("Exported GPX did not pass independent validation")
        elif output.exists():
            raise RuntimeError("Unvalidated route exported")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("caches", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cases", type=Path, default=Path(__file__).with_suffix(".csv"))
    parser.add_argument("--region", action="append")
    for field in ("ukc", "overhead", "lateral", "turn"):
        parser.add_argument("--"+field, type=float, required=True)
    args = parser.parse_args()
    args.binary = args.binary.resolve(strict=True)
    args.output.mkdir()
    report = {}
    with args.cases.open() as cases:
        for record in csv.DictReader(cases):
            name = record["region"]
            if args.region and name not in args.region:
                continue
            if not name.replace("-", "").isalnum() or name in report:
                raise ValueError("Expected unique region directory names")
            report[name] = probe(args, record, args.output / name)
            (args.output / "summary.json").write_text(json.dumps(report, indent=2))
    if not report or not any("prepared" in r for r in report.values()):
        raise SystemExit("No eligible regional inputs")


if __name__ == "__main__":
    main()
