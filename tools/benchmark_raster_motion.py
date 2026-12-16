#!/usr/bin/env python3
"""Measure single-sheet raster motion on an isolated Xvfb display.

Build both viewers with tools/raster_motion_profile.patch first. See
docs/raster-scaling.md for cache setup, cameras and metric definitions.
"""
import argparse
import ctypes as c
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import shutil
from statistics import median
import subprocess
import tempfile
import time


@dataclass
class Frame:
    at: float
    x: float
    y: float
    scale: float
    tiles: float
    level: float
    refined: float
    coverage: float
    uploads: float

    def sharp(self):
        return self.tiles > 0 and self.tiles == self.level and abs(self.coverage - 1) < 0.0001

    def ready(self):
        return self.sharp() and self.tiles == self.refined


def now():
    return time.monotonic_ns() / 1e6


def frames(log):
    for line in log.read_text(errors="replace").splitlines():
        if line.startswith("RasterFrame ") and len(line.split()) == 10:
            yield Frame(*map(float, line.split()[1:]))


def wait_for_page(process, log, scale, after=0):
    deadline = now() + 15000
    while process.poll() is None and now() < deadline:
        samples = list(frames(log))
        if samples:
            last = samples[-1]
            if last.at > after and abs(last.scale - scale) < 0.0001 and last.ready():
                return
        time.sleep(0.008)
    raise RuntimeError("No complete page. Check the profile patch and installed sheets.\n" +
                       log.read_text(errors="replace")[-1000:])


class Input:
    def __init__(self):
        self.x = c.CDLL("libX11.so.6")
        self.xt = c.CDLL("libXtst.so.6")
        self.x.XOpenDisplay.restype = c.c_void_p
        self.display = c.c_void_p(self.x.XOpenDisplay(None))
        if not self.display:
            raise RuntimeError("Run in a private Xvfb display")

    def send(self, action):
        for down in (1, 0):
            if action in ("+", "-"):
                self.xt.XTestFakeButtonEvent(self.display, 4 if action == "+" else 5, down, 0)
            else:
                code = self.x.XKeysymToKeycode(self.display, self.x.XStringToKeysym(action.encode()))
                self.xt.XTestFakeKeyEvent(self.display, code, down, 0)
        self.x.XFlush(self.display)


def replay(binary, seed, town, mode, keys, cold, settle, no_prefetch):
    provider, cell, lon, lat = {"callao": ("peru", "2235", -77.15, -12.048),
                                "santos": ("brasil", "1712", -46.34, -23.918)}[town]
    if mode == "pan":
        actions = ["Right"] * 11 + ["Down"] * 6 + ["Left"] * 8 + ["Up"] * 6
        delay, scale = (55 if town == "callao" else 65), 1.90
    else:
        actions = "++++++------" if mode == "step" else "++++++++--------"
        delay, scale = (0 if mode == "step" else 95), 4.45
    dx = 480 * scale / 111319.49
    dy = 300 * scale * math.cos(math.radians(lat)) / 111319.49
    box = f"{lon-dx},{lat-dy},{lon+dx},{lat+dy}"
    with tempfile.TemporaryDirectory() as tmp:
        cache = Path(tmp) / "cache"
        log = Path(tmp) / "viewer.log"
        shutil.copytree(seed, cache, ignore=shutil.ignore_patterns("raster-tiles"))
        if cold:
            for path in cache.rglob("*"):
                if path.is_file():
                    with path.open("rb") as f:
                        os.fsync(f.fileno())
                        os.posix_fadvise(f.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)
        command = [binary, "--offline", "--cache-dir", cache, "--chart-provider", provider,
                   "--chart-cell", f"{provider}:{cell}", "--view", box, "--size", "960x600",
                   "--no-relief", "--msaa", "1", "--prepare-jobs", "4", "--profile"]
        if no_prefetch:
            command.extend(["--prefetch-nm", "0"])
        with log.open("w") as out:
            process = subprocess.Popen(command, stdout=out, stderr=out)
        events = []
        started = False
        try:
            wait_for_page(process, log, scale)
            started = True
            keys.xt.XTestFakeMotionEvent(keys.display, 0, 480, 300, 0)
            keys.x.XFlush(keys.display)
            time.sleep(0.30)
            position = 0
            for action in actions:
                position += int(action == "+") - int(action == "-")
                target = scale * 2 ** (-position / 4)
                start = now()
                keys.send(action)
                events.append((start, action, target))
                if not delay:
                    wait_for_page(process, log, target, start)
                time.sleep((delay or 75) / 1000)
            wait_for_page(process, log, scale)
            time.sleep(settle)
            io = dict(s.split(": ") for s in Path(f"/proc/{process.pid}/io").read_text().splitlines())
        finally:
            if process.poll() is None:
                if started:
                    keys.send("Escape")
                else:
                    process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        if process.returncode:
            raise RuntimeError(f"Viewer exited with {process.returncode}")
        samples = list(frames(log))

    x, y = samples[0].x, samples[0].y
    first, sharp, ready = [], [], []
    for i, (start, action, target) in enumerate(events):
        x += 72 * scale * ((action == "Right") - (action == "Left"))
        y += 72 * scale * ((action == "Up") - (action == "Down"))
        end = events[i + 1][0] if i + 1 < len(events) else start + (delay or 15000)
        matching = [f for f in samples if start <= f.at < end and abs(f.scale - target) < 0.0001
                    and (mode != "pan" or math.hypot(f.x - x, f.y - y) < 0.01)]
        first.append(round(matching[0].at - start, 2) if matching else None)
        sharp.append(next((round(f.at - start, 2) for f in matching if f.sharp()), None))
        ready.append(next((round(f.at - start, 2) for f in matching if f.ready()), None))
    result = dict(viewer=binary, town=town, mode=mode, prefetch=not no_prefetch,
                  events=len(events), uploads=int(samples[-1].uploads),
                  first_ms=first, level_ms=sharp, filtered_ms=ready, ready=sum(t is not None for t in ready))
    if mode == "step" and None not in ready:
        result.update(level_in_ms=median(sharp[:6]), filtered_in_ms=median(ready[:6]), back_ms=median(ready[6:]))
    result.update({k: int(io[k]) for k in ("read_bytes", "write_bytes", "rchar")})
    print(json.dumps(result), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewers", nargs="+")
    parser.add_argument("--cache-dir", type=Path, required=True, help="small offline seed copied per trial")
    parser.add_argument("--town", choices=("callao", "santos"), default="callao")
    parser.add_argument("--mode", choices=("pan", "step", "burst"), default="step")
    parser.add_argument("--repeat", type=int, default=1)
    parser.add_argument("--cold", action="store_true", help="evict only the copied files from the OS cache")
    parser.add_argument("--no-prefetch", action="store_true", help="pass --prefetch-nm 0 to the viewer")
    parser.add_argument("--settle", type=float, default=0.15, help="extra idle seconds before measuring I/O")
    args = parser.parse_args()
    keys = Input()
    for i in range(args.repeat):
        for viewer in (reversed(args.viewers) if i % 2 else args.viewers):
            replay(viewer, args.cache_dir, args.town, args.mode, keys, args.cold, args.settle, args.no_prefetch)


if __name__ == "__main__":
    main()
