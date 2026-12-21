#!/usr/bin/env python3
"""Compare two installed BBN binaries on the same Vulkan display."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time

VIEWS = {
    "world": "-179,-68,179,76",
    "europe": "-16,34,35,62",
    "mediterranean": "-6,30,37,46",
    "norway": "3,58,16,65",
    "baltic": "15,57,26,63",
    "japan": "128,30,148,45",
    "indonesia": "95,-10,141,7",
    "caribbean": "-85,9,-60,25",
    "hawaii": "-161,18,-154,23",
    "andes": "-83,-38,-57,-9",
    "alps": "5,44,16,48",
    "mariana": "138,8,153,21",
    "greenland": "-65,59,-14,79",
    "dateline": "169,-24,-170,-10",
    "harbor": "-74.07,40.66,-73.99,40.73",
}
MODES = {"flat": ["--no-relief"], "shaded": ["--relief-mode", "shaded"],
         "tilt45": ["--relief-mode", "exploration", "--tilt", "45"],
         "tilt65": ["--relief-mode", "exploration", "--tilt", "65"]}


def capture(binary, cache, output, name, mode, repeat):
    stem = f"{name}-{mode}-{repeat}"
    command = [binary, "--cache-dir", cache, "--offline", "--basemap-only",
               "--view=" + VIEWS[name], "--size", "1152x720", "--prefetch-nm", "0",
               "--profile", "--frames", "12", *MODES[mode]]
    if repeat == 0:
        command += ["--snapshot", output / f"{name}-{mode}.png"]
    start = time.monotonic()
    proc = subprocess.run(["/usr/bin/time", "-f", "max_kib=%M", *command],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90, text=True)
    elapsed = time.monotonic() - start
    (output / f"{stem}.log").write_text(proc.stdout)
    if proc.returncode or "Profile: frames=" not in proc.stdout:
        raise RuntimeError(f"{stem}: {proc.stdout[-1200:]}")
    metrics = {k: float(v) for k, v in re.findall(r"\b(\w+)=([0-9.e+-]+)\b", proc.stdout)
               if k in {"cpu_ms", "gpu_render_ms", "cpu_p95_ms", "avg_terrain_triangles",
                        "max_kib", "relief_upload_mib", "vector_upload_bytes"}}
    for phase, value in re.findall(r"Relief (draft|settled) first frame after ([\d.e+-]+) s", proc.stdout):
        metrics[phase + "_ms"] = 1000 * float(value)
    level = re.findall(r"Basemap runtime \| resolution ([\w-]+)", proc.stdout)
    return dict(view=name, mode=mode, repeat=repeat, wall_ms=round(elapsed * 1000, 2),
                level=level[-1] if level else None, **metrics)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--osm", action="store_true", help="also install and compare through OSM Medium")
    args = parser.parse_args()
    builds = [("before", args.before.resolve()), ("after", args.after.resolve())]
    args.output.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as work, (args.output / "profiles.jsonl").open("w") as log:
        for source in (["bundled", "osm"] if args.osm else ["bundled"]):
            if source == "osm":
                try:
                    subprocess.run([builds[1][1], "--cache-dir", Path(work) / "osm",
                                    "--install-basemap", "medium"], check=True, timeout=420)
                except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                    print(f"::warning::OSM comparison unavailable. {error}")
                    continue
            for name in VIEWS:
                for mode in MODES:
                    if source == "osm" and mode != "flat":
                        continue
                    count = 4 if name in {"world", "europe", "japan", "harbor"} else 1
                    for repeat in range(count):
                        for label, binary in builds[::(-1 if repeat % 2 else 1)]:
                            output = args.output / source / label
                            output.mkdir(exist_ok=True, parents=True)
                            cache = Path(work) / ("osm" if source == "osm" else f"{label}-{name}-{mode}")
                            row = capture(binary, cache, output, name, mode, repeat)
                            result = json.dumps(dict(build=label, source=source, **row))
                            print(result, flush=True)
                            print(result, file=log, flush=True)


if __name__ == "__main__":
    main()
