#!/usr/bin/env python3
r"""Compare offline BBN preparation using a snapshot of downloaded chart/terrain inputs.

Example:
    python3 tools/benchmark_preparation.py ./baseline/chartplotter ./candidate/chartplotter \
        --cache-dir ~/.cache/chartplotter --mode both --install-enc --safety-reopen --stage-profile --jobs 8

Cold means no prepared chart meshes, normalized terrain, feature database or relief observations for that run.
Both builds must report normalized regional terrain for a terrain preparation comparison.
File copying is outside the timer. The OS filesystem cache is shared between runs.
"""
import argparse
from collections import defaultdict
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
from statistics import median
import subprocess
import tempfile
import time

from render_world_relief import terrain_payload_fingerprint


def copy_inputs(source, target):
    # GNU cp on Debian can reflink on supporting filesystems. Dereference symlinks
    # so the benchmark's writes always stay inside its private cache.
    subprocess.run(["cp", "-RL", "--preserve=mode,timestamps", "--reflink=auto",
                    "--", str(source), str(target)], check=True)


SAFETY_REOPEN = ("--safety-depth", "3", "--safety-contour", "5", "--shallow-contour", "2",
                 "--deep-contour", "20", "--depth-shades", "2")


@dataclass
class Run:
    wall: float
    cpu_seconds: float
    peak_rss_kib: int
    storage_read_bytes: int
    storage_write_bytes: int
    targets: frozenset
    products: dict
    normalized: int
    built: int | None
    reused: int | None
    normalization_seconds: float | None
    skipped: int
    cache_bytes: int
    scanned: int
    reportrayed: int
    diagnostics: list


def run(binary, cache, kind, jobs, extra=()):
    option = "--prepare-cached" if kind == "enc" else "--prepare-cached-relief"
    command = [binary, option, "--offline", "--profile", "--prepare-jobs", str(jobs),
               "--cache-dir", cache, *extra]
    # Wait on the specific child to measure its process peak and CPU time. A
    # temporary log lets the child write without waiting for a pipe reader.
    with tempfile.TemporaryFile(mode="w+t", encoding="utf-8", errors="replace") as log:
        start = time.monotonic()
        with subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT) as process:
            try:
                _, status, usage = os.wait4(process.pid, 0)
            except BaseException:
                process.kill()
                raise
            process.returncode = os.waitstatus_to_exitcode(status)
        wall = time.monotonic() - start
        log.seek(0)
        output = log.read()
    normalized = skipped = 0
    built = reused = normalization_seconds = None
    if kind == "enc":
        summary = re.search(r"^Cached ENC meshes ready: (\d+)/(\d+)\b", output, re.M)
        products_pattern = "dataset-generations/*/prepared/**/*.mesh"
        entry_pattern = r"^\[\d+/\d+\] (\S+) "
    else:
        summary = re.search(r"^Cached regional terrain ready: (\d+)/(\d+) \(([\d.e+-]+) s\)", output, re.M)
        products_pattern = "normalized-terrain-v*/world.sqlite3"
        entry_pattern = r"^\[\d+/\d+\] relief (\S+) "
        if summary:
            normalized = int(summary[1])
            normalization_seconds = float(summary[3])
            fallback = re.search(r"^Regional tiles left on worldwide terrain: (\d+)$", output, re.M)
            skipped = int(fallback[1]) if fallback else 0
        work = re.search(r"^Regional terrain preparation \| built (\d+) \| reused (\d+) "
                         r"\| skipped (\d+) \| failed (\d+)$", output, re.M)
        if work is not None:
            built, reused = int(work[1]), int(work[2])
    entries = re.findall(entry_pattern, output, re.M)
    targets = frozenset(entries)
    if (process.returncode or not summary or not entries or int(summary[1]) + skipped != int(summary[2])
            or int(summary[2]) != len(entries)
            or len(entries) != len(targets)):
        raise RuntimeError(f"{binary} failed to prepare a complete nonempty {kind} batch\n{output}")
    products = {}
    for product in cache.glob(products_pattern):
        stat = product.stat()
        if not stat.st_size:
            raise RuntimeError(f"Empty preparation product {product}")
        fingerprint = stat.st_mtime_ns if kind == "enc" else terrain_payload_fingerprint(product)
        products[product.relative_to(cache)] = stat.st_size, fingerprint
    if not products:
        raise RuntimeError(f"No prepared {kind} products found")
    cache_bytes = sum(path.stat().st_size for path in cache.rglob("*") if path.is_file())
    diagnostics = [line for line in output.splitlines() if line.startswith((
        "Preparation ", "Managed estimates,", "Terrain ", "Relief profile (", "Relief counters:", "Relief memory:"))]
    # Linux wait4 reports storage I/O in 512-byte accounting units.
    return Run(wall, usage.ru_utime + usage.ru_stime, usage.ru_maxrss,
               usage.ru_inblock * 512, usage.ru_oublock * 512, targets, products, normalized, built, reused,
               normalization_seconds, skipped, cache_bytes,
               len(re.findall(r"^Preprocessing ", output, re.M)),
               len(re.findall(r"^Preparing safety portrayal for ", output, re.M)), diagnostics)


def report(repetition, label, kind, state, result, prior=None, diagnostics=False):
    changed = len(result.products)
    if prior is not None:
        paths = result.products.keys() | prior.products.keys()
        changed = sum(result.products.get(path, (0, None))[1] != prior.products.get(path, (0, None))[1]
                      for path in paths)
    work = f"{result.built} built, {result.reused} reused, " if result.built is not None else ""
    stage = f"{result.normalization_seconds:.3f} s terrain preparation, " if result.normalization_seconds is not None else ""
    print(f"Run {repetition + 1} {label} {kind} {state}: {len(result.targets)} targets, "
          f"{result.wall:.3f} s, {len(result.targets) / result.wall:.2f} targets/s, "
          f"{result.cpu_seconds / result.wall:.2f} mean active CPU cores, "
          f"RSS {result.peak_rss_kib / 1024:.1f} MiB, "
          f"storage read/write {result.storage_read_bytes:,}/{result.storage_write_bytes:,} bytes, "
          f"{changed}/{len(result.products)} derived payloads changed, {result.normalized} normalized regional tiles, "
          f"{work}{stage}"
          f"{result.skipped} tiles left on worldwide terrain, "
          f"{sum(size for size, _ in result.products.values()):,} derived bytes, "
          f"{result.cache_bytes:,} total cache bytes, "
          f"{result.scanned} source preprocesses, {result.reportrayed} safety portrayals", flush=True)
    if diagnostics:
        for line in result.diagnostics:
            print(f"  {line}", flush=True)


def benchmark(args, root, jobs):
    print(f"\nPreparation with {jobs} requested workers", flush=True)
    raw = root / "inputs"
    raw.mkdir()
    directories = ["noaa", "providers", "portrayal"]
    if args.mode != "enc":
        directories += ["relief-v1", "world-relief-v1"]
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
                        installed = run(binary, cache, "enc", jobs)
                        compare_targets("enc", installed.targets)
                    cold = run(binary, cache, kind, jobs)
                    warm = run(binary, cache, kind, jobs)
                    phases = [("cold", cold, None), ("warm", warm, cold)]
                    if kind == "enc" and args.safety_reopen:
                        reopen = run(binary, cache, kind, jobs, SAFETY_REOPEN)
                        phases.append(("safety", reopen, warm))
                finally:
                    shutil.rmtree(cache)
                cold_payloads = {path: signature for path, (_, signature) in cold.products.items()}
                warm_payloads = {path: signature for path, (_, signature) in warm.products.items()}
                if cold_payloads != warm_payloads:
                    raise RuntimeError(f"{binary} warm {kind} run changed derived payloads")
                for state, result, prior in phases:
                    compare_targets(kind, result.targets)
                    times[kind, state, label].append(result.wall)
                    report(repetition, label, kind, state, result, prior, args.stage_profile)

    print("\nMode     State    Baseline (s)   Candidate (s)   Speedup")
    for kind in modes:
        states = ("cold", "warm", "safety") if kind == "enc" and args.safety_reopen else ("cold", "warm")
        for state in states:
            old, new = (median(times[kind, state, label]) for label, _ in builds)
            print(f"{kind:8} {state:6} {old:14.3f} {new:15.3f} {old / new:8.2f}x")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--cache-dir", required=True, type=Path, help="cache containing downloaded source packages or elevation tiles")
    parser.add_argument("--mode", choices=["enc", "relief", "both"], default="both")
    parser.add_argument("--install-enc", action="store_true", help="run untimed 2D preparation before measuring cold relief")
    parser.add_argument("--safety-reopen", action="store_true",
                        help="also measure a prepared ENC cache with changed safety settings and two depth shades")
    parser.add_argument("--stage-profile", action="store_true",
                        help="print the engine's resource, worker and relief stage diagnostics")
    parser.add_argument("--jobs", type=int, action="append",
                        help="worker count, repeated for a scaling sweep (default 8)")
    parser.add_argument("--runs", type=int, default=3, help="number of cold/warm pairs per binary")
    parser.add_argument("--work-dir", type=Path, default=Path(tempfile.gettempdir()),
                        help="existing filesystem with room for two copies of the input and prepared outputs")
    args = parser.parse_args()
    worker_counts = tuple(dict.fromkeys(args.jobs or (8,)))
    if (not args.cache_dir.is_dir() or not args.work_dir.is_dir() or args.runs < 1
            or any(not 1 <= jobs <= 64 for jobs in worker_counts)):
        parser.error("provide existing directories, at least one run, and 1–64 jobs")
    if args.work_dir.resolve().is_relative_to(args.cache_dir.resolve()):
        parser.error("choose a temporary workspace outside the input cache")
    for jobs in worker_counts:
        with tempfile.TemporaryDirectory(prefix="bbn-prep-", dir=args.work_dir.resolve()) as folder:
            benchmark(args, Path(folder), jobs)


if __name__ == "__main__":
    main()
