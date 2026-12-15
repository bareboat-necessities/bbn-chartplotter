#!/usr/bin/env python3
"""Inspect inventory and area caches and the offline terrain and certificate fixtures."""
from pathlib import Path
import argparse
import json

from summary import connect, groups


def strings(db, table, fields):
    totals = {}
    for field in fields.split():
        total, distinct = db.execute(f"""
            SELECT sum(n*b),sum(b) FROM
            (SELECT count(*) n,length(cast({field} AS BLOB)) b FROM {table} GROUP BY {field})""").fetchone()
        totals[field] = [total, distinct]
    return totals


def ancillary(path, table, fields):
    with connect(path) as db:
        return dict(bytes=path.stat().st_size, rows=db.execute(f'SELECT count(*) FROM {table}').fetchone()[0],
                    strings=strings(db, table, fields), objects={k: n for k, n in db.execute(
                        'SELECT name,sum(pgsize) FROM dbstat GROUP BY name')})


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('paired', type=Path)
    cli.add_argument('terrain', type=Path)
    args = cli.parse_args()
    report = dict(string_columns=['bytes', 'distinct_bytes'])
    for group in groups:
        cache = args.paired / 'after-3' / group
        item = ancillary(cache / 'chart-inventory.sqlite', 'revision',
                         'source fingerprint provider_version producer horizontal sounding elevation')
        files = [p for p in cache.rglob('*.sqlite') if 'geometry' in p.parts]
        counts = [0, 0, 0]
        for p in files:
            with connect(p) as db:
                values = db.execute('SELECT count(*),sum(length(digest)),sum(length(positions)) FROM chunks').fetchone()
                counts = [prior + (v or 0) for prior, v in zip(counts, values)]
        item['area'] = dict(files=len(files), bytes=sum(p.stat().st_size for p in files), chunks=counts[0],
                            digest_bytes=counts[1], positions=counts[2])
        report[group] = item
    report['terrain'] = ancillary(args.terrain / 'normalized-terrain-v3/world.sqlite3', 'terrain_tiles',
                                  'generation source version datum')
    report['catalog'] = ancillary(args.terrain / 'relief-v1/source-catalog.sqlite3', 'source_catalog',
                                  'source datum path identity')
    report['certificates'] = ancillary(args.terrain / 'certificates.sqlite3', 'terrain_certificates_v1', 'generation')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
