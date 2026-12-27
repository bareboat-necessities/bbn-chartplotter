"""Compare bounded A* and Dijkstra runs on generated offline island passages."""
import argparse
import math
import os
from pathlib import Path
import subprocess

from routing_regions import run


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    folder = args.output.resolve()
    folder.mkdir()
    os.environ["XDG_DATA_HOME"] = str(folder / "vessel")
    cache = folder / "island"
    binary = args.build / "chartplotter"
    subprocess.run([args.build / "navigation-query-tests", "--routing-fixture", cache, "island"], check=True)
    run(binary, folder, cache, "prepare", ["--prepare-routing-cached"])
    print("visibility_limit,lateral_m,offset_deg,astar_nm,dijkstra_nm,astar_expansions,dijkstra_expansions")
    for budget in (2, 2048):
        for lateral in (0, 5):
            for offset in (-.001, 0, .001):
                vessel = ["--vessel-length", "10", "--vessel-beam", "3", "--vessel-draft", "2",
                          "--vessel-air-draft", "14", "--minimum-ukc", ".5",
                          "--minimum-lateral-clearance", str(lateral)]
                lengths, expanded = [], []
                for algorithm in ("astar", "dijkstra"):
                    name = f"{budget}-{lateral}-{offset}-{algorithm}"
                    gpx = folder / (name + ".gpx")
                    args_for_run = ["--route-from", f"-.01,{offset}", "--route-to", f".01,{offset}",
                                    "--routing-mode", "shortestDistance", "--routing-algorithm", algorithm,
                                    "--routing-visibility-vertices", str(budget), "--route-export", gpx, *vessel]
                    result = run(binary, folder, cache, name, args_for_run, True)
                    if not result["validated"] or result["points"] <= 2 or not result["searchExpansions"]:
                        raise RuntimeError(f"{name} did not produce an independently checked detour")
                    check = run(binary, folder, cache, name+"-check", ["--validate-route", gpx, *vessel], True)
                    if not check["validated"] or not math.isclose(result["distanceNM"], check["distanceNM"]):
                        raise RuntimeError(f"{name} GPX did not round trip")
                    lengths.append(result["distanceNM"])
                    expanded.append(result["searchExpansions"])
                print(budget, lateral, offset, *lengths, *expanded, sep=",", flush=True)
                if not math.isclose(*lengths, rel_tol=1e-8):
                    raise RuntimeError("A* and Dijkstra disagree on the same test graph")


if __name__ == "__main__":
    main()
