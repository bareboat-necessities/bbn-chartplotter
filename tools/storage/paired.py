#!/usr/bin/env python3
"""Three interleaved pairs. Keep the last two caches for physical measurements."""
from pathlib import Path
import argparse
import json
import shutil
import subprocess

from prepare import run

groups = ('noaa', 'inland', 'osea')


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ('baseline', 'candidate', 'inputs', 'output'):
        cli.add_argument(name, type=Path)
    args = cli.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True)
    for index in range(3):
        sides = [('before', args.baseline), ('after', args.candidate)]
        for name, folder in (sides[::-1] if index % 2 else sides):
            dest = root / f'{name}-{index + 1}'
            for group in groups:
                print(name, index + 1, flush=True)
                run(folder.resolve() / 'chartplotter', args.inputs.resolve(), dest, group)
                with (dest / (group + '-read.json')).open('w') as stream:
                    subprocess.run([folder.resolve() / 'storage-read', dest / group / 'features.sqlite'],
                                   stdout=stream, check=True)
        for group in groups:
            for suffix, fields in (('.json', ('meshes', 'records')), ('-read.json', ('model', 'queries'))):
                a, b = (json.loads((root / f'{side}-{index + 1}' / (group + suffix)).read_text())
                        for side in ('before', 'after'))
                for key in fields:
                    if a[key] != b[key] or not a[key]:
                        raise ValueError(f'{group} {key} mismatch on run {index + 1}')
        if index < 2:
            for side, _ in sides:
                for group in groups:
                    shutil.rmtree(root / f'{side}-{index + 1}' / group)


if __name__ == '__main__':
    main()
