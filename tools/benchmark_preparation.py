#!/usr/bin/env python3
r"""Compare offline BBN preparation using a snapshot of downloaded chart/terrain inputs.

Example:
    python3 tools/benchmark_preparation.py ./old/chartplotter ./new/chartplotter \
        --cache-dir ~/.cache/chartplotter --mode both --install-enc --jobs 8

Cold means no prepared meshes, feature database or relief observations for that run.
File copying is outside the timer. The OS filesystem cache is shared between runs.
"""
import argparse
from collections import defaultdict
from pathlib import Path
import re
import shutil
from statistics import median
import subprocess
import tempfile
import time


def copy_inputs(source, target):
    # GNU cp on Debian can reflink on supporting filesystems. Dereference symlinks
    # so the benchmark's writes always stay inside its private cache.
    subprocess.run(["cp", "-RL", "--preserve=mode,timestamps", "--reflink=auto",
                    "--", str(source), str(target)], check=True)


def run(binary, cache, kind, jobs):
    option = "--prepare-cached" if kind == "enc" else "--prepare-cached-relief"
    start = time.monotonic()
    result = subprocess.run([binary, option, "--offline", "--prepare-jobs", str(jobs),
                             "--cache-dir", cache], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, errors="replace")
    wall = time.monotonic() - start
    output = result.stdout
    summary = re.search(r"^Cached (?:ENC|relief) meshes ready: (\d+)/(\d+) ", output, re.M)
    entries = re.findall(r"^\[\d+/\d+\] (?:relief )?(\S+) ", output, re.M)
    targets = frozenset(entries)
    if (result.returncode or not summary or int(summary[1]) == 0 or summary[1] != summary[2]
            or int(summary[1]) != len(entries) or len(entries) != len(targets)):
        raise RuntimeError(f"{binary} failed to prepare a complete nonempty {kind} batch\n{output}")
    pattern = "dataset-generations/*/prepared/**/*.mesh" if kind == "enc" else "relief-mesh-v*/*.mesh"
    products = {}
    for mesh in cache.glob(pattern):
        stat = mesh.stat()
        if not stat.st_size:
            raise RuntimeError(f"Empty mesh {mesh}")
        products[mesh.relative_to(cache)] = (stat.st_size, stat.st_mtime_ns)
    if not products:
        raise RuntimeError(f"No prepared {kind} meshes found")
    return wall, targets, products


def benchmark(args, root):
    raw = root / "inputs"
    raw.mkdir()
    directories = ["noaa", "providers", "portrayal"]
    if args.mode != "enc":
        directories += ["relief-v1", "vdatum-v2"]
    for name in directories:
        path = args.cache_dir / name
        if path.is_dir():
            copy_inputs(path, raw / name)

    builds = [("baseline", args.baseline.resolve()), ("candidate", args.candidate.resolve())]
    modes = ["enc", "relief"] if args.mode == "both" else [args.mode]
    times = defaultdict(list)
    expected = {}
    cache = root / "cache"

    def compare_targets(kind, targets):
        if expected.setdefault(kind, targets) != targets:
            raise RuntimeError(f"The {kind} workload changed between runs")

    for repetition in range(args.runs):
        for label, binary in (builds if repetition % 2 == 0 else reversed(builds)):
            for kind in modes:
                # Each command gets the same absolute cache path and immutable inputs.
                copy_inputs(raw, cache)
                try:
                    if kind == "relief" and args.install_enc:
                        _, installed, _ = run(binary, cache, "enc", args.jobs)
                        compare_targets("enc", installed)
                    cold, targets, fresh = run(binary, cache, kind, args.jobs)
                    warm, checked, reused = run(binary, cache, kind, args.jobs)
                finally:
                    shutil.rmtree(cache)
                compare_targets(kind, targets)
                if checked != targets or fresh != reused:
                    raise RuntimeError(f"{binary} warm {kind} run changed its targets or rewrote meshes")
                for state, wall in (("cold", cold), ("warm", warm)):
                    times[kind, state, label].append(wall)
                print(f"Run {repetition + 1} {label} {kind}: {len(targets)} targets, "
                      f"{len(fresh)} mesh files, {sum(s for s, _ in fresh.values()):,} bytes, "
                      f"cold {cold:.3f} s, warm {warm:.3f} s", flush=True)

    print("\nMode     State    Baseline (s)   Candidate (s)   Speedup")
    for kind in modes:
        for state in ("cold", "warm"):
            old, new = (median(times[kind, state, label]) for label, _ in builds)
            print(f"{kind:8} {state:6} {old:14.3f} {new:15.3f} {old / new:8.2f}x")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--cache-dir", required=True, type=Path, help="cache containing downloaded source packages or elevation tiles")
    parser.add_argument("--mode", choices=["enc", "relief", "both"], default="both")
    parser.add_argument("--install-enc", action="store_true", help="run untimed 2D preparation before measuring cold relief")
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--runs", type=int, default=3, help="number of cold/warm pairs per binary")
    parser.add_argument("--work-dir", type=Path, default=Path(tempfile.gettempdir()),
                        help="existing filesystem with room for two copies of the input and prepared outputs")
    args = parser.parse_args()
    if not args.cache_dir.is_dir() or not args.work_dir.is_dir() or args.runs < 1 or not 1 <= args.jobs <= 64:
        parser.error("provide existing directories, at least one run, and 1–64 jobs")
    if args.work_dir.resolve().is_relative_to(args.cache_dir.resolve()):
        parser.error("choose a temporary workspace outside the input cache")
    with tempfile.TemporaryDirectory(prefix="bbn-prep-", dir=args.work_dir.resolve()) as folder:
        benchmark(args, Path(folder))


if __name__ == "__main__":
    main()
