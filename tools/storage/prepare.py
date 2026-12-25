#!/usr/bin/env python3
"""Run offline chartplotter cold, warm and changed-safety passes on fresh caches."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import time

from osea_catalog import FILE

CELLS = (Path(__file__).parent / 'osea-cells.txt').read_text().split()


def prepared_digests(cache, db):
    """Verify each new order key before comparing the same artifacts to the baseline."""
    orders = None
    if any(row[1] == 'record_order' for row in db.execute('PRAGMA table_info(dataset)')):
        orders = {(key, format(order % (1 << 64), "x")) for key, order in db.execute('SELECT fingerprint,record_order FROM dataset')}
    digests = []
    for path in cache.glob('dataset-generations/*/p/*/*/*'):
        if path.suffix not in ('.manifest', '.mesh'):
            continue
        payload = path.read_bytes()
        if not payload:
            raise ValueError(f'empty artifact: {path}')
        if orders is not None:
            bundle = path.parents[3]
            version = path.parents[1].name
            match = re.fullmatch(r'(\d+)-([0-9a-f]{1,16})', version)
            if not match or (bundle.name, match[2]) not in orders:
                raise ValueError(f'wrong record order: {path}')
            if path.suffix == '.manifest':
                mesh = path.with_suffix('.mesh')
                actual = f'"{mesh.relative_to(bundle).as_posix()}"'.encode()
                if not mesh.is_file() or payload.splitlines()[3] != actual:
                    raise ValueError(f'wrong manifest mesh: {path}')
                # Ignore only the per-run record order when comparing equivalent caches.
                payload = payload.replace(actual, actual.replace(version.encode(), match[1].encode()), 1)
        digests.append(hashlib.sha256(payload).hexdigest())
    return sorted(digests)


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
            '--cache-dir', cache, '--feature-db', cache / 'features.sqlite']
    if group == 'osea':
        provider = cache / 'providers/openseamap'
        provider.mkdir(parents=True)
        shutil.copyfile(inputs / FILE.format('europe'), provider / FILE.format('europe'))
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
        result['meshes'] = prepared_digests(cache, con)
        if len(result['meshes']) != 3 * len(expected):
            raise ValueError(f'expected two meshes and one manifest per cell in {cache}')
    (directory / (group + '.json')).write_text(json.dumps(result, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ['binary', 'inputs', 'output']:
        parser.add_argument(name, type=Path)
    parser.add_argument('groups', nargs='*', default=['noaa', 'inland', 'osea'])
    options = parser.parse_args()
    for group in options.groups:
        run(options.binary.resolve(), options.inputs.resolve(), options.output.resolve(), group)
