#!/usr/bin/env python3
"""Exercise alternative physical layouts on the actual compact records."""
from contextlib import closing
from pathlib import Path
import itertools
import json
import sqlite3
import statistics
import sys
import tempfile
import time


def sample(source, directory, page, layout, strategy):
    dest = Path(directory) / 'sample.sqlite'
    with closing(sqlite3.connect(dest)) as db:
        db.execute(f'PRAGMA page_size={page}')
        db.execute('PRAGMA journal_mode=WAL')
        db.execute('PRAGMA synchronous=FULL')
        db.execute('PRAGMA cache_size=-2048')
        db.execute("ATTACH DATABASE ? AS src", (str(source),))
        ddl, = db.execute("SELECT sql FROM src.sqlite_master WHERE name='dataset_record'").fetchone()
        indices = [r[0] for r in db.execute("SELECT sql FROM src.sqlite_master WHERE tbl_name='dataset_record' "
                                            "AND type='index' AND sql IS NOT NULL")]
        if layout == 'without':
            ddl = ddl.replace('id INTEGER PRIMARY KEY,', 'id INTEGER UNIQUE,')
            ddl = ddl.replace('UNIQUE (dataset_id, ordinal)', 'PRIMARY KEY (dataset_id, ordinal)') + ' WITHOUT ROWID'
        if layout == 'split':
            ddl = ddl[:ddl.index('payload BLOB')] + 'UNIQUE (dataset_id, ordinal))'
            db.execute('CREATE TABLE body(id INTEGER PRIMARY KEY, payload BLOB, geometry BLOB)')
        db.execute(ddl)
        if strategy == 'full':
            indices = [i.split(' WHERE')[0] for i in indices]
        t = time.monotonic()
        db.execute('BEGIN')

        def build():
            for index in indices:
                db.execute(index)
        if strategy != 'deferred':
            build()
        cols = ','.join(row[1] for row in db.execute('pragma main.table_info(dataset_record)'))
        order = 'source_id' if strategy == 'unordered' else 'id'
        load = f'INSERT INTO main.dataset_record SELECT {cols} FROM src.dataset_record'
        if strategy == 'batched':
            for dataset, in db.execute('SELECT id FROM src.dataset ORDER BY id'):
                db.execute(load + ' WHERE dataset_id=? ORDER BY id', (dataset,))
                db.commit()
        else:
            db.execute(load + ' ORDER BY ' + order)
        if layout == 'split':
            db.execute('INSERT INTO body SELECT id,payload,geometry FROM src.dataset_record ORDER BY id')
        if strategy == 'deferred':
            build()
        db.commit()
        insert = time.monotonic() - t
        wal = Path(str(dest) + '-wal').stat().st_size
        t = time.monotonic()
        db.execute('PRAGMA wal_checkpoint(TRUNCATE)').fetchall()
        checkpoint = time.monotonic() - t
        t = time.monotonic()
        query = 'SELECT sum(length(payload)+ifnull(length(geometry),0)) FROM (SELECT payload,geometry FROM main.dataset_record'
        if layout == 'split':
            query += ' JOIN body USING(id)'
        db.execute(query + ' ORDER BY dataset_id,ordinal)').fetchone()
        scan = time.monotonic() - t
        overflow, unused = db.execute("select sum(pagetype='overflow'),sum(unused) from dbstat").fetchone()
        return dict(size=dest.stat().st_size, wal=wal, overflow=overflow, unused=unused,
                    insert=insert, scan=scan, checkpoint=checkpoint)


def main():
    for page, layout, strategy in itertools.product([4096, 8192, 16384], ['rowid', 'without', 'split'],
                                                    ['ordered', 'unordered', 'deferred', 'batched', 'full']):
        if strategy != 'ordered' and (page, layout) != (4096, 'rowid'):
            continue
        trials = []
        for _ in range(3):
            with tempfile.TemporaryDirectory() as tmp:
                trials.append(sample(Path(sys.argv[1]).resolve(), tmp, page, layout, strategy))
        print(json.dumps(dict(page=page, layout=layout, strategy=strategy,
                              **{k: statistics.median(t[k] for t in trials) for k in trials[0]})), flush=True)


if __name__ == '__main__':
    main()
