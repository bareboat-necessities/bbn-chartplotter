#!/usr/bin/env python3
"""Repeat wall-clock read benchmarks on the last caches retained by paired.py."""
import argparse
import json
from pathlib import Path
from statistics import median
import subprocess

from paired import groups
from summary import QUERIES, load


def summarize(runs):
    rates = [sum(r['records'] for r in run) / sum(r['seconds'] for r in run) for run in runs]
    result = dict(records_per_s=round(median(rates)), rates=list(map(round, rates)))
    for query in QUERIES:
        times = sorted(t for run in runs for r in run for t in r[query + '_samples'])
        result[query] = dict(n=len(times), median_us=round(median(times), 2),
                             p95_us=round(times[(len(times) * 95 - 1) // 100], 2))
    return result


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('paired', type=Path)
    cli.add_argument('baseline', type=Path, help='original storage build directory')
    cli.add_argument('previous', type=Path, help='schema 6 build before the reader changes')
    cli.add_argument('candidate', type=Path, help='schema 6 build with the reader changes')
    cli.add_argument('--rounds', type=int, default=9)
    cli.add_argument('--readers-only', choices=groups, help='alternate the two schema 6 readers on one group')
    args = cli.parse_args()
    if args.rounds < 1:
        cli.error('rounds must be positive')
    before, after = args.paired / 'before-3', args.paired / 'after-3'
    selected = (args.readers_only,) if args.readers_only else groups
    reference = {g: load(before / (g + '-read.json')) for g in selected}
    builds = [('baseline', args.baseline, before), ('previous', args.previous, after),
              ('candidate', args.candidate, after)]
    if args.readers_only:
        builds = builds[1:]
    results = {name: [] for name, _, _ in builds}
    for _ in range(args.rounds):
        for name, build, folder in builds:
            run = {}
            for group in selected:
                row = json.loads(subprocess.check_output(
                    [build.resolve() / 'storage-read', folder / group / 'features.sqlite']))
                for field in ('model', 'queries', 'records'):
                    if row[field] != reference[group][field]:
                        raise ValueError(f'{name} {group} {field} mismatch')
                run[group] = row
            results[name].append(run)
        builds = builds[1:] + builds[:1]
    report = {}
    for name, runs in results.items():
        report[name] = {g: summarize([[r[g]] for r in runs]) for g in selected}
        if len(selected) > 1:
            report[name]['all'] = summarize([list(r.values()) for r in runs])
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
