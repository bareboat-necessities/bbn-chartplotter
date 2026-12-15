#!/usr/bin/env python3
"""Run offline chartplotter cold, warm and changed-safety passes on fresh caches."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import time

CELLS = (Path(__file__).parent / 'osea-cells.txt').read_text().split()


def measure(command, cache, log):
    wal = cache / 'features.sqlite-wal'
    peak = staging = 0
    with log.open('wb') as output:
        start = time.monotonic()
        child = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT)
        while True:
            pid, status, usage = os.wait4(child.pid, os.WNOHANG)
            if pid:
                child.returncode = os.waitstatus_to_exitcode(status)
                break
            try:
                peak = max(peak, wal.stat().st_size)
            except (FileNotFoundError, PermissionError):
                pass
            # Sample live preparation spools, including ones unlinked while open.
            sizes = {}
            for folder in cache.glob('dataset-generations/*/.staging-*'):
                for path in folder.rglob('*'):
                    try:
                        if path.is_file():
                            stat = path.stat()
                            sizes[stat.st_dev, stat.st_ino] = stat.st_size
                    except FileNotFoundError:
                        pass
            try:
                for fd in Path(f'/proc/{child.pid}/fd').iterdir():
                    try:
                        if '/.staging-' in os.readlink(fd):
                            stat = fd.stat()
                            sizes[stat.st_dev, stat.st_ino] = stat.st_size
                    except (FileNotFoundError, PermissionError):
                        pass
            except (FileNotFoundError, PermissionError):
                pass
            staging = max(staging, sum(sizes.values()))
            time.sleep(.01)
        elapsed = time.monotonic() - start
        if child.returncode:
            raise RuntimeError(log.read_text()[-2000:])
    return dict(seconds=elapsed, rss_kib=usage.ru_maxrss, wal=peak, open_staging=staging,
                output_blocks=usage.ru_oublock)


def run(binary, inputs, directory, group):
    cache = directory / group
    cache.mkdir(parents=True)
    (cache / "portrayal").mkdir()
    shutil.copy(inputs / "Signed101_PC_2.1.0.zip", cache / "portrayal")
    args = [binary, '--offline', '--prepare-only', '--prepare-jobs', '1', '--no-relief',
            '--cache-dir', cache]
    if group == 'osea':
        provider = cache / 'providers/openseamap'
        provider.mkdir(parents=True)
        shutil.copyfile(inputs / 'europe-catalog-v2.json', provider / 'europe-catalog-v2.json')
        (provider / 'packages').symlink_to((inputs / 'packages').resolve(), target_is_directory=True)
        args += ['--chart-provider', 'openseamap']
        for cell in CELLS:
            args += ['--chart-cell', 'openseamap:' + cell]
        expected = CELLS
    else:
        files = sorted((inputs / group).glob('*.000'))
        if not files:
            raise ValueError(f"missing {group} input cells")
        args += files
        expected = [f.stem for f in files]
    result = {}
    for phase in ['cold', 'warm', 'safety']:
        if phase == 'safety':
            args += ['--safety-depth', '10', '--safety-contour', '10', '--shallow-contour', '2',
                     '--deep-contour', '30', '--depth-shades', '4']
        result[phase] = measure(args, cache, cache / (phase + '.log'))
        print(group, phase, result[phase], flush=True)
    db = cache / 'features.sqlite'
    with sqlite3.connect(db.resolve().as_uri() + '?mode=ro', uri=True) as con:
        if sorted(row[0] for row in con.execute('select cell from dataset')) != sorted(expected):
            raise ValueError(f'incomplete {group} installation')
        if con.execute('pragma quick_check').fetchone() != ('ok',):
            raise ValueError(f'corrupt {group} database')
        result['bytes'] = db.stat().st_size
        result['dbstat'] = {row[0]: row[1:] for row in con.execute(
            "select name,sum(pgsize),sum(payload),sum(unused),sum(pagetype='overflow') "
            "from dbstat group by name")}
        result['records'] = con.execute('select count(*) from dataset_record').fetchone()[0]
    result['meshes'] = sorted(hashlib.sha256(path.read_bytes()).hexdigest()
                              for path in cache.glob('dataset-generations/*/prepared/**/*')
                              if path.is_file() and path.stat().st_size)
    (directory / (group + '.json')).write_text(json.dumps(result, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ['binary', 'inputs', 'output']:
        parser.add_argument(name, type=Path)
    parser.add_argument('groups', nargs='*', default=['noaa', 'inland', 'osea'])
    options = parser.parse_args()
    for group in options.groups:
        run(options.binary.resolve(), options.inputs.resolve(), options.output.resolve(), group)
