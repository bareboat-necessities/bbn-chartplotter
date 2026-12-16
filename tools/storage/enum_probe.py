#!/usr/bin/env python3
"""Compare identical revision rows in two temporary SQLite tables.

Use the inventory created by storage-catalog CATALOG --revisions NEW_DIRECTORY.
The source stays read-only. This is an isolated size test, not an inventory writer.
"""
import argparse
from hashlib import sha256
from pathlib import Path
import sqlite3

# Experiment-only integers. The production schema still stores text.
VALUES = {'producer': {'© OpenStreetMap contributors': 10},
          'standard': {'osea-v2': 7, 'osea-v3': 8}}


def projected(source, numeric):
    schema, = source.execute("SELECT sql FROM sqlite_schema WHERE name='revision'").fetchone()
    columns = [row[1] for row in source.execute("PRAGMA table_info(revision)")]
    indices = {columns.index(key): table for key, table in VALUES.items()}
    if numeric:
        for name in VALUES:
            pattern = name + ' TEXT NOT NULL'
            if schema.count(pattern) != 1:
                raise ValueError('Unexpected schema')
            schema = schema.replace(pattern, name + ' NOT NULL')
    db = sqlite3.connect(':memory:')
    db.execute('PRAGMA page_size=4096')
    db.execute(schema)

    def rows():
        for record in source.execute('SELECT * FROM revision ORDER BY id'):
            entry = list(record)
            if numeric:
                for n, table in indices.items():
                    entry[n] = table.get(entry[n], entry[n])
            yield entry

    db.executemany('INSERT INTO revision VALUES(' + ','.join('?' for _ in columns) + ')', rows())
    db.commit()
    digest = sha256()
    count = 0
    for record in db.execute('SELECT * FROM revision ORDER BY id'):
        row = list(record)
        for i, table in indices.items():
            if isinstance(row[i], int):
                row[i] = next(k for k, v in table.items() if v == row[i])
        digest.update(repr(row).encode('utf-8'))
        count += 1
    size, payload = db.execute("SELECT sum(pgsize),sum(payload) FROM dbstat WHERE name='revision'").fetchone()
    db.close()
    return count, digest.hexdigest(), size, payload


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('source', type=Path)
    args = cli.parse_args()
    db = sqlite3.connect(args.source.resolve().as_uri() + '?mode=ro', uri=True)
    original = projected(db, False)
    trial = projected(db, True)
    if original[:2] != trial[:2] or not original[0]:
        raise ValueError('Empty inventory or changed revision content')
    print('format rows digest table_bytes payload_bytes')
    print('text', *original)
    print('integer', *trial)
    db.close()


if __name__ == '__main__':
    main()
