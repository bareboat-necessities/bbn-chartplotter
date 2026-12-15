#!/usr/bin/env python3
"""Compare full-store page choices, one production staging transaction per generation."""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
from statistics import median
import subprocess
import tempfile


def sample(build, source, size):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / 'features.sqlite'
        with closing(sqlite3.connect(path)) as db:
            db.execute(f'PRAGMA page_size={size}')
            db.execute('VACUUM')
        row = json.loads(subprocess.check_output([build / 'storage-pages', source, path]))
        with closing(sqlite3.connect(path)) as db:
            if db.execute('PRAGMA page_size').fetchone()[0] != size:
                raise RuntimeError('unexpected page size')
            row['bytes'] = path.stat().st_size
            row['overflow'], row['unused'] = db.execute(
                "select sum(pagetype='overflow'),sum(unused) from dbstat").fetchone()
        read = json.loads(subprocess.check_output([build / 'storage-read', path]))
        row.update({k: read[k] for k in ('get_us', 'inspect_us', 'text_us', 'spatial_us')})
        row['records_per_s'] = read['records'] / read['seconds']
        return row, (read['model'], read['queries'])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('build', type=Path)
    cli.add_argument('source', type=Path)
    args = cli.parse_args()
    rows = {size: [] for size in (4096, 8192, 16384)}
    sizes = list(rows)
    expected = None
    for i in range(3):
        for size in sizes[i:] + sizes[:i]:
            row, check = sample(args.build.resolve(), args.source.resolve(), size)
            if expected and expected != check:
                raise ValueError('model or query mismatch')
            expected = check
            rows[size].append(row)
    print(json.dumps({size: {k: median(row[k] for row in trials) for k in trials[0]}
                      for size, trials in rows.items()}, indent=2))


if __name__ == '__main__':
    main()
