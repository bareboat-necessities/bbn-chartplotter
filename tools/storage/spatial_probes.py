#!/usr/bin/env python3
"""Compare disjoint R-tree scans with schema 7's original OR, using identical ordered keys."""
import argparse
import random
import sqlite3
from pathlib import Path
from statistics import median
from time import perf_counter

BASE = """dataset_record f JOIN dataset d ON d.id=f.dataset_id JOIN feature_extent e ON e.id=f.id
WHERE e.north>=?1 AND e.south<=?2 AND ((e.east>=?3 AND e.west<=?4) OR e.east-e.west>180)"""
SPLIT = """(SELECT id FROM feature_extent WHERE north>=?1 AND south<=?2 AND east>=?3 AND west<=?4
UNION ALL SELECT id FROM feature_extent WHERE north>=?1 AND south<=?2 AND east>=0 AND west<=0
AND east-west>180 AND (east<?3 OR west>?4)) e CROSS JOIN dataset_record f ON f.id=e.id
JOIN dataset d ON d.id=f.dataset_id WHERE 1"""
KEYS = """ AND f.name IS NOT NULL AND +f.dataset_id IN (SELECT id FROM dataset)
AND (?5=0 OR (d.cell,d.source,d.member,d.fingerprint,f.ordinal) >
(SELECT p.cell,p.source,p.member,p.fingerprint,r.ordinal FROM dataset_record r
JOIN dataset p ON p.id=r.dataset_id WHERE r.id=?5))
ORDER BY d.cell,d.source,d.member,d.fingerprint,f.ordinal LIMIT ?6"""


def fixture(dense):
    db = sqlite3.connect(':memory:')
    # Only the columns read by the key scans. No geometry or inventory costs.
    db.executescript('''CREATE TABLE dataset(id INTEGER PRIMARY KEY,cell,source,member,fingerprint);
        CREATE TABLE dataset_record(id INTEGER PRIMARY KEY,dataset_id,ordinal,name);
        CREATE VIRTUAL TABLE feature_extent USING rtree(id,west,east,south,north);''')
    db.executemany("INSERT INTO dataset VALUES(?,?,0,0,0)", ((i, str(i)) for i in range(20)))
    rng = random.Random(21)
    def boxes():
        for i in range(100000):
            x = rng.uniform(-74.4, -73.6) if dense else rng.uniform(-179.99, 179.99)
            y = rng.uniform(40.3, 41.1) if dense else rng.uniform(39, 43)
            if i % 4000 < 2:
                w = (178, 179.8)[i % 2]
                yield i+1, -w, w, 40.6, 40.8
            else:
                yield i+1, x, min(180, x+.025), y, y+.025
    db.executemany("INSERT INTO feature_extent VALUES(?,?,?,?,?)", boxes())
    db.execute("INSERT INTO dataset_record SELECT id,id%20,id,'' FROM feature_extent")
    return db


def trial(db, name, x, y, width):
    r = width / 2
    bounds = (max(-90, y-r), min(90, y+r), max(-180, x-r), min(180, x+r))
    queries = ['SELECT f.id FROM ' + join + KEYS for join in (BASE, SPLIT)]
    def rows(i, key=0, limit=26):
        return list(db.execute(queries[i], (*bounds, key, limit)))
    ordered = rows(0, 0, -1)
    if rows(1, 0, -1) != ordered:
        raise ValueError('ordered keys differ')
    if len(ordered) > 25:
        for i in (0, 1):
            if rows(i, ordered[24][0]) != ordered[25:51]:
                raise ValueError('continuation differs')
    times = [[], []]
    for turn in range(9):
        for i in (turn % 2, 1-turn % 2):
            start = perf_counter()
            result = rows(i)
            times[i].append(1000*(perf_counter()-start))
            if result != ordered[:26]:
                raise ValueError('first page differs')
    print(name, width, len(ordered), *(round(median(t), 4) for t in times), flush=True)


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('chart', nargs='*', help='database,lon,lat (all datasets visible)')
    args = cli.parse_args()
    print('database width ids original_ms split_ms')
    if not args.chart:
        for dense in (True, False):
            db = fixture(dense)
            trial(db, 'dense' if dense else 'spread', -74, 40.7, .2)
            if not dense:
                trial(db, 'spread', 0, 0, 360)
    for spec in args.chart:
        path, x, y = spec.rsplit(',', 2)
        db = sqlite3.connect(Path(path).resolve().as_uri() + '?mode=ro', uri=True)
        for width in (.004, .02, .05, .2, 1, 5, 30, 90, 180):
            trial(db, path, float(x), float(y), width)
