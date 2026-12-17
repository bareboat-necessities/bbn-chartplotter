#!/usr/bin/env python3
"""Compare native Vulkan PNGs after the paired measurements, on the same device."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

VIEWS = {
    'harbor': ('osea', '--chart-provider openseamap --view=2.99,39.868,3.11,39.935'),
    'harbor-close': ('osea', '--chart-provider openseamap --view=3.074,39.895,3.091,39.906'),
    'coastal': ('osea', '--chart-provider openseamap --view=2.36,39.51,3.56,40.15'),
    'gibraltar': ('osea', '--chart-provider openseamap --view=-5.45,36.08,-5.31,36.18'),
    'new-york': ('noaa', 'US5NYCBG.000 US5NYCDG.000'),
    'boston': ('noaa', 'US5BOSCD.000'),
    'weser': ('inland', '1W7WE220.000'),
    'allegheny': ('inland', 'U37AG001.000'),
}


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ('baseline_exe', 'candidate_exe', 'inputs', 'output', 'images'):
        cli.add_argument(name, type=Path)
    args = cli.parse_args()
    args.images.mkdir(parents=True, exist_ok=True)
    result = {}
    for side, binary in (('before', args.baseline_exe), ('after', args.candidate_exe)):
        for view, (group, options) in VIEWS.items():
            cache = args.output / (side + '-3') / group
            png = args.images / (side + '-' + view + '.png')
            cmd = [binary.resolve(), '--offline', '--no-relief', '--cache-dir', cache.resolve(),
                   '--size', '1100x760', '--prepare-jobs', '1', '--snapshot', png.resolve()]
            cmd += [args.inputs.resolve() / group / s if s.endswith('.000') else s for s in options.split()]
            with png.with_suffix('.log').open('wb') as log:
                subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=True)
            stats = re.search(r'Ready with (\d+) ENC cell.*?, (\d+) render batches and (\d+) triangles',
                              png.with_suffix('.log').read_text())
            if not stats or not all(int(n) for n in stats.groups()):
                raise RuntimeError(f'empty chart in {png}')
            row = dict(cells=int(stats[1]), batches=int(stats[2]), triangles=int(stats[3]),
                       sha256=hashlib.sha256(png.read_bytes()).hexdigest())
            if row != result.setdefault(view, row):
                raise RuntimeError(f'render mismatch in {png}')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
