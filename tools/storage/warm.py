#!/usr/bin/env python3
"""Repeat cache-hit startup without /proc polling, alternating which executable goes first."""
from pathlib import Path
import argparse
import json
from statistics import median
import subprocess
import time

from paired import groups
from prepare import CELLS


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ('baseline', 'candidate', 'inputs', 'output'):
        cli.add_argument(name, type=Path)
    args = cli.parse_args()
    sides = [('before', args.baseline), ('after', args.candidate)]
    runs = {side: [] for side, _ in sides}
    for i in range(12):
        for side, build in sides:
            row = {}
            for group in groups:
                cache = (args.output / (side + '-3') / group).resolve()
                if not (cache / 'features.sqlite').is_file():
                    raise RuntimeError(f'missing warm cache {cache}')
                cmd = [build.resolve() / 'chartplotter', '--offline', '--prepare-only', '--prepare-jobs',
                       '1', '--no-relief', '--cache-dir', cache]
                if group == 'osea':
                    cmd += ['--chart-provider', 'openseamap']
                    for cell in CELLS:
                        cmd += ['--chart-cell', 'openseamap:' + cell]
                else:
                    cmd += sorted((args.inputs.resolve() / group).glob('*.000'))
                t = time.monotonic()
                log = subprocess.check_output(cmd, stderr=subprocess.STDOUT)
                row[group] = round(time.monotonic() - t, 6)
                if b'Preprocessing ' in log or b'Ready with ' not in log:
                    raise RuntimeError(log.decode(errors='replace'))
            row['all'] = round(sum(row.values()), 6)
            runs[side].append(row)
        sides.reverse()
    medians = {side: {k: median(r[k] for r in rows) for k in rows[0]} for side, rows in runs.items()}
    print(json.dumps(dict(median_seconds=medians, runs=runs), indent=2))


if __name__ == '__main__':
    main()
