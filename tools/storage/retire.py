#!/usr/bin/env python3
"""Check all scores after collecting and reinstalling the largest cell of each provider group."""
from contextlib import closing
from pathlib import Path
import argparse
import json
import sqlite3
import subprocess
import tempfile

from summary import connect, groups, ranks


def check(cache, binary, table):
    with tempfile.TemporaryDirectory() as directory:
        copy = Path(directory) / 'features.sqlite'
        inventory = copy.with_name('chart-inventory.sqlite')
        original = cache / copy.name
        for path in (inventory, copy):
            with connect(cache / path.name) as src, closing(sqlite3.connect(path)) as dst:
                src.backup(dst)
        with closing(sqlite3.connect(copy)) as db:
            cell, fingerprint = db.execute("""SELECT cell,fingerprint FROM dataset d JOIN dataset_record r
                ON d.id=r.dataset_id GROUP BY d.id ORDER BY count(*) DESC,cell LIMIT 1""").fetchone()
            db.execute('UPDATE generation_inventory_path SET path=?', (str(inventory.resolve()),))
            db.commit()
            result = dict(cell=cell, initial=ranks(db, table))
        # Only the private inventory copy changes. Make this generation eligible for collection.
        with closing(sqlite3.connect(inventory)) as db:
            db.execute("DELETE FROM head WHERE collection='installed' AND active IN "
                       "(SELECT id FROM revision WHERE fingerprint=?)", (fingerprint,))
            db.commit()
        for action in ('retire', 'reinstall'):
            subprocess.run([binary, original, copy, fingerprint, action], check=True)
            with closing(sqlite3.connect(copy)) as db:
                db.execute("INSERT INTO feature_text(feature_text) VALUES('integrity-check')")
                db.commit()
                result[action] = ranks(db, table)
        if result['initial'] != result['reinstall'] or result['retire']['hits'] >= result['initial']['hits']:
            raise ValueError(f'unexpected scores in {cache}')
        return result


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ('baseline', 'candidate', 'output'):
        cli.add_argument(name, type=Path)
    args = cli.parse_args()
    report = {}
    for group in groups:
        for side, build, table in [('before', args.baseline, 'feature'), ('after', args.candidate, 'dataset_record')]:
            item = check(args.output / (side + '-3') / group, build.resolve() / 'storage-retire', table)
            if item != report.setdefault(group, item):
                raise ValueError(f'{group} order or score mismatch')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
