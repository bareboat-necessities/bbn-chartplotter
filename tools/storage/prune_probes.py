#!/usr/bin/env python3
"""Isolate ranking and deletion. Report warm file-backed writer hold times and WAL size."""
from pathlib import Path
import sqlite3
from statistics import median
from tempfile import TemporaryDirectory
from time import perf_counter
import shutil

ORDER = """SELECT t.id FROM terrain_tiles t JOIN terrain_activity a ON t.id=a.id
WHERE protected=0 ORDER BY last_access + min(accesses,16)*900 + min(cost_ms,1440)*5 +
prepared*1800 + CASE WHEN t.zoom=0 THEN 28800 ELSE max(0,5-t.zoom)*600 END, t.id LIMIT ?"""


def measure(path, batch):
    target = path.with_name('run.db')
    shutil.copyfile(path, target)
    db = sqlite3.connect(target, isolation_level=None)
    db.executescript('PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;'
                     'PRAGMA wal_autocheckpoint=128;')
    holds = []
    peak = 0
    start = perf_counter()
    for _ in range(128 // batch):
        before = perf_counter()
        db.execute('BEGIN IMMEDIATE')
        keys = list(db.execute(ORDER, (batch,)))
        for key in keys:
            db.execute('DELETE FROM terrain_tiles WHERE id=?', key)
            db.execute('PRAGMA page_count').fetchone()
            db.execute('PRAGMA freelist_count').fetchone()
        db.commit()
        holds.append((perf_counter()-before)*1000)
        peak = max(peak, Path(str(target)+'-wal').stat().st_size)
    elapsed = 1000*(perf_counter()-start)
    retained = list(db.execute('SELECT id FROM terrain_tiles ORDER BY id'))
    db.close()
    return elapsed, max(holds), peak, retained


def main(path):
    db = sqlite3.connect(path)
    db.executescript('''PRAGMA auto_vacuum=INCREMENTAL;
        CREATE TABLE terrain_tiles(id INTEGER PRIMARY KEY,zoom INTEGER,samples BLOB);
        CREATE TABLE terrain_activity(id INTEGER PRIMARY KEY REFERENCES terrain_tiles ON DELETE CASCADE,
            last_access,accesses,cost_ms,prepared,protected);''')
    db.executemany('INSERT INTO terrain_tiles VALUES(?,?,zeroblob(?))',
                   ((i, 8 if i else 0, 512 if i%5 else 4096) for i in range(10000)))
    db.execute('INSERT INTO terrain_activity SELECT id,id,1,0,0,id=0 FROM terrain_tiles')
    db.commit()
    db.close()
    samples = {b: [] for b in (1, 8, 16, 32, 64)}
    for i in range(5):
        for b in (samples if i%2 == 0 else reversed(samples)):
            elapsed, worst, wal, retained = measure(path, b)
            if retained != [(0,)] + [(k,) for k in range(129, 10000)]:
                raise ValueError('wrong eviction order')
            samples[b].append((elapsed, worst, wal))
    print('rows total_ms longest_lock_ms wal_bytes (medians)')
    for b, rows in samples.items():
        print(b, *(round(median(m), 3) for m in zip(*rows)))


if __name__ == '__main__':
    with TemporaryDirectory() as tmp:
        main(Path(tmp)/'seed.db')
