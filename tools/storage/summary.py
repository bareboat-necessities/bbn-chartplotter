#!/usr/bin/env python3
"""Validate paired results and report measured costs and byte contributions."""
import argparse
from contextlib import closing
import hashlib
import json
from pathlib import Path
import sqlite3
from statistics import median
import subprocess

from paired import groups

HERE = Path(__file__).parent
PHASES = ('cold', 'warm', 'safety')
QUERIES = ('get', 'inspect', 'text', 'spatial')


def load(file):
    return json.loads(file.read_text())


def connect(file):
    return closing(sqlite3.connect(file.resolve().as_uri() + '?mode=ro', uri=True))


def trials(folder, selected):
    runs = [load(folder / (group + '.json')) for group in selected]
    reads = [load(folder / (group + '-read.json')) for group in selected]
    if [r['records'] for r in runs] != [r['records'] for r in reads]:
        raise ValueError('incomplete replay')
    stats = {phase + '_s': sum(r[phase]['seconds'] for r in runs) for phase in PHASES}
    for key in ('rss_kib', 'wal', 'open_staging'):
        stats[key] = max(r[phase][key] for r in runs for phase in PHASES)
    stats['cold_out_blocks'] = sum(r['cold']['output_blocks'] for r in runs)
    stats['bytes'] = sum(r['bytes'] for r in runs)
    stats['records_per_s'] = sum(r['records'] for r in reads) / sum(r['seconds'] for r in reads)
    for query in QUERIES:
        times = sorted(t for read in reads for t in read[query + '_samples'])
        stats[query + '_p95_us'] = times[(len(times)*95-1)//100]
    return {k: round(v, 6) for k, v in stats.items()}


def ranks(db, table):
    # Exhaustive ordered (cell, identity, score) list, including results beyond the UI limit.
    terms = (HERE / 'read.cpp').read_text().split('terms[]{')[1].split('};')[0]
    digest = hashlib.sha256()
    hits = 0
    for term in json.loads('[' + terms + ']'):
        query = f"""SELECT d.cell,f.source_id,rank FROM feature_text t
            JOIN {table} f ON t.rowid=f.id JOIN dataset d ON f.dataset_id=d.id
            WHERE feature_text MATCH ? ORDER BY rank,d.cell,f.source_id,f.id"""
        digest.update(term.encode())
        for cell, source, score in db.execute(query, ('"' + term + '"',)):
            digest.update(json.dumps([cell, source, score.hex()]).encode())
            hits += 1
    return dict(hits=hits, sha256=digest.hexdigest())


def plans(db, cache):
    db.execute('attach database ? as generation_inventory',
               ((cache / 'chart-inventory.sqlite').resolve().as_uri() + '?mode=ro',))
    source = (HERE.parents[1] / 'src/charts/feature_store/schema.cpp').read_text()
    marker = 'CREATE TEMP VIEW visible_dataset AS SELECT d.*'
    db.execute(marker + source.split(marker)[1].split(')sql')[0])
    search = """SELECT d.cell,f.source_id,f.type,f.source_type,f.name,f.west,f.south,f.east,f.north
                FROM dataset_record f JOIN dataset d ON d.id=f.dataset_id {}
                WHERE f.name IS NOT NULL AND +f.dataset_id IN (SELECT id FROM visible_dataset) AND ({})
                ORDER BY {}d.cell,f.source_id,f.id LIMIT 25"""
    queries = dict(
        spatial=search.format('JOIN feature_extent e ON e.id=f.id',
                              'e.north>=39 AND e.south<=40 AND e.east>=3 AND e.west<=4', ''),
        text=search.format('JOIN feature_text t ON t.rowid=f.id', "feature_text MATCH 'road'", 'rank,'),
        classes=search.format('', '(f.type=2 AND f.name IS NOT NULL) OR (f.source_type=2 AND f.name IS NOT NULL)', ''),
        identity='SELECT ordinal FROM dataset_record WHERE dataset_id=1 AND record_kind=0 AND source_id=1',
        links='SELECT * FROM dataset_link WHERE dataset_id=1 AND record_ordinal=1 ORDER BY ordinal',
        replay='SELECT * FROM dataset_record WHERE dataset_id=1 ORDER BY ordinal')
    return {k: [r[3] for r in db.execute('EXPLAIN QUERY PLAN ' + q)] for k, q in queries.items()}


def value_size(column):
    # Actual SQLite record body bytes excluding serial type in the header.
    return f"""CASE WHEN typeof({column})='integer' THEN
        CASE WHEN {column} IN (0,1) THEN 0 WHEN {column} BETWEEN -128 AND 127 THEN 1
        WHEN {column} BETWEEN -32768 AND 32767 THEN 2 WHEN {column} BETWEEN -8388608 AND 8388607 THEN 3
        WHEN {column} BETWEEN -2147483648 AND 2147483647 THEN 4
        WHEN {column} BETWEEN -140737488355328 AND 140737488355327 THEN 6 ELSE 8 END
        ELSE coalesce(length(cast({column} AS blob)),0) END"""


def physical(folder, group, side, audit):
    cache = folder / group
    stats = load(folder / (group + '.json'))
    objects = stats['dbstat']
    new = side == 'after'
    with connect(cache / 'features.sqlite') as db:
        def scalar(sql):
            return db.execute(sql).fetchone()[0] or 0
        def columns(table, names):
            return scalar('SELECT sum(' + '+'.join(map(value_size, names.split())) + ') FROM ' + table)
        def pages(prefix):
            return sum(o[0] for name, o in objects.items() if name.startswith(prefix))

        if scalar('PRAGMA integrity_check') != 'ok' or db.execute('PRAGMA foreign_key_check').fetchone():
            raise RuntimeError('integrity check failed')
        names = {r[0] for r in db.execute("SELECT name FROM sqlite_schema WHERE type='index'")}
        geometry = scalar('SELECT sum(length(geometry)) FROM dataset_record')
        fields = scalar('SELECT sum(length(payload)) FROM dataset_record')
        if new:
            dictionary = scalar('SELECT sum(length(extensions)) FROM dataset')
            owners = scalar('SELECT count(owner) FROM dataset_record')
            referenced = scalar('SELECT sum(length(p.payload)) FROM dataset_record r JOIN dataset_record p ON r.owner=p.id')
            if fields + referenced != audit['before_sharing'] or dictionary != audit['dictionary']:
                raise RuntimeError('encoded byte count mismatch')
            duplicate = 0
        else:
            geometry += scalar('SELECT sum(length(geometry)) FROM feature')
            fields -= 17 * stats['records'] + 32 * audit['bounds']
            duplicate = columns('feature', 'attributes source_attributes')
            dictionary = owners = referenced = 0
        sizes = dict(database=stats['bytes'], records=stats['records'], typed=fields, json=duplicate,
                     attributes=fields + duplicate + dictionary, dictionary=dictionary,
                     fts=pages('feature_text_'), rtree=pages('feature_extent_'),
                     indexes=sum(o[0] for name, o in objects.items() if name in names),
                     geometry=geometry, overflow_pages=sum(o[3] for o in objects.values()),
                     unused=sum(o[2] for o in objects.values()), shared=owners, shared_bytes=referenced,
                     identifiers=columns('dataset_record', 'source_id source_type type conversion'),
                     targets=columns('dataset_link', 'target_layer target_id association role'),
                     inventory=(cache / 'chart-inventory.sqlite').stat().st_size,
                     area_cache=sum(p.stat().st_size for p in cache.rglob('*.sqlite') if 'geometry' in p.parts))
        score = ranks(db, 'dataset_record' if new else 'feature')
        return dict(sizes=sizes, dbstat=objects), score, plans(db, cache) if new and group == 'osea' else None


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('output', type=Path, help='paired.py output')
    cli.add_argument('audit', type=Path, help='candidate storage-audit executable')
    args = cli.parse_args()
    root = args.output
    report = dict(sqlite=sqlite3.sqlite_version, dbstat_columns=['bytes', 'payload', 'unused', 'overflow_pages'],
                  audit={}, checks={})
    for group in groups:
        audit = json.loads(subprocess.check_output([args.audit.resolve(), root / 'after-3' / group / 'features.sqlite']))
        report['audit'][group] = audit
        for side in ('before', 'after'):
            row = report.setdefault(side, {})
            row[group], scores, plan = physical(root / (side + '-3'), group, side, audit)
            if plan:
                report['plans'] = plan
            for i in range(1, 4):
                folder = root / f'{side}-{i}'
                read = load(folder / (group + '-read.json'))
                run = load(folder / (group + '.json'))
                checks = dict(scores=scores, model=read['model'], queries=read['queries'],
                              files=len(run['meshes']), sha256=hashlib.sha256(''.join(run['meshes']).encode()).hexdigest())
                if checks != report['checks'].setdefault(group, checks):
                    raise ValueError(f'comparison mismatch in {folder} for {group}')
    for side in ('before', 'after'):
        row = report[side]
        row['all'] = {'sizes': {k: sum(row[g]['sizes'][k] for g in groups) for k in row[groups[0]]['sizes']}}
        for group in (*groups, 'all'):
            passes = [trials(root / f'{side}-{i}', groups if group == 'all' else [group]) for i in range(1, 4)]
            row[group]['medians'] = {k: median(p[k] for p in passes) for k in passes[0]}
            row[group]['runs'] = passes
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
