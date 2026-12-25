#!/usr/bin/env python3
"""Interrupt eight-worker OSea preparation in three fresh private caches and verify recovery."""
import argparse
from contextlib import closing
import json
from pathlib import Path
import shutil
import signal
import sqlite3
import subprocess
import tempfile
import time

from osea_catalog import FILE
from prepare import CELLS


def verify(path):
    with closing(sqlite3.connect(path)) as db:
        if db.execute('PRAGMA integrity_check').fetchone() != ('ok',) or db.execute('PRAGMA foreign_key_check').fetchone():
            raise ValueError('integrity failure after interruption')
        db.execute("INSERT INTO feature_text(feature_text) VALUES ('integrity-check')")
        return db.execute('SELECT count(*),coalesce(sum(record_count),0) FROM dataset').fetchone()


def interrupt(build, inputs, folder, limit, expected):
    (folder / 'portrayal').mkdir()
    shutil.copy(inputs / 'Signed101_PC_2.1.0.zip', folder / 'portrayal')
    provider = folder / 'providers/openseamap'
    provider.mkdir(parents=True)
    shutil.copy(inputs / FILE.format('europe'), provider)
    (provider / 'packages').symlink_to(inputs / 'packages', target_is_directory=True)
    args = [build / 'chartplotter', '--offline', '--prepare-only', '--prepare-jobs', '8', '--no-relief',
            '--cache-dir', folder, '--chart-provider', 'openseamap']
    for cell in CELLS:
        args += ['--chart-cell', 'openseamap:' + cell]
    db = folder / 'features.sqlite'
    wal = folder / 'features.sqlite-wal'
    with (folder / 'cold.log').open('wb') as stream:
        proc = subprocess.Popen(args, stdout=stream, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 300
            while proc.poll() is None:
                try:
                    size = wal.stat().st_size
                except FileNotFoundError:
                    size = 0
                if size >= limit:
                    break
                if time.monotonic() > deadline:
                    raise TimeoutError('no WAL growth')
                time.sleep(.003)
        finally:
            if proc.poll() is None:
                proc.kill()
            status = proc.wait()
    if status != -signal.SIGKILL:
        raise RuntimeError(f'interruption missed the transaction, process exited with {status}')
    interim = verify(db)
    with (folder / 'restart.log').open('wb') as stream:
        if subprocess.call(args, stdout=stream, stderr=subprocess.STDOUT, timeout=300):
            raise RuntimeError((folder / 'restart.log').read_text()[-1000:])
    complete = verify(db)
    read = json.loads(subprocess.check_output([build / 'storage-read', db]))
    if any(read[k] != expected[k] for k in ('model', 'queries')) or complete != (len(CELLS), read['records']):
        raise ValueError('recovered model or queries differ from an uninterrupted run')
    return dict(wal=size, interrupted=interim, recovered=complete, model=read['model'], queries=read['queries'])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ('build', 'inputs', 'report'):
        cli.add_argument(name, type=Path)
    args = cli.parse_args()
    expected = json.loads(args.report.read_text())['checks']['osea']
    results = []
    for limit in (128 * 1024, 2 * 1024 * 1024, 10 * 1024 * 1024):
        with tempfile.TemporaryDirectory() as scratch:
            results.append(interrupt(args.build.resolve(), args.inputs.resolve(), Path(scratch), limit, expected))
    print(json.dumps(results, indent=2))


if __name__ == '__main__':
    main()
