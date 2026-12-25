#!/usr/bin/env python3
"""Pin the benchmark OSEA views without depending on mutable regional releases."""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import re

from osea_catalog import FILE, load
from prepare import CELLS


def physical(name):
    return ('b4' + name[2:] if name[1] == '5' else name) + '.osea'


def benchmark_tiles(catalog):
    ids = {physical(name) for name in CELLS}
    selected = [row for row in catalog['tiles'] if row['id'] in ids]
    if len(selected) != len(ids) or {row['id'] for row in selected} != ids:
        raise ValueError('missing or duplicate benchmark cells')
    views = set()
    for row in selected:
        counts = row['features']
        sizes = (2,) if row['id'].startswith('b4_') else (1,)
        if not isinstance(counts, list) or len(counts) not in sizes:
            raise ValueError('invalid view counts for ' + row['id'])
        if row['pack'] not in catalog['assets']:
            raise ValueError('missing pack for ' + row['id'])
        for i in range(len(counts)):
            views.add('b' + str(int(row['id'][1]) + i) + row['id'][2:-5])
    if not set(CELLS) <= views:
        raise ValueError('catalog is missing benchmark views')
    return selected


def read_slice(tile, candidates, directory):
    size = tile['length']
    for path in candidates:
        if path.stat().st_size != size:
            continue
        payload = path.read_bytes()
        if len(payload) == size and hashlib.sha256(payload).hexdigest() == tile['sha256']:
            return payload
    original = tile['pack']
    if Path(original).name != original or not original.endswith('.pack'):
        raise ValueError('invalid pack filename')
    pack = directory / original
    if pack.is_file():
        with pack.open('rb') as f:
            f.seek(tile['offset'])
            payload = f.read(size)
        if len(payload) == size and hashlib.sha256(payload).hexdigest() == tile['sha256']:
            return payload
    raise ValueError('missing slice or tile digest mismatch for ' + tile['id'])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('catalog', type=Path)
    cli.add_argument('--check-catalog', action='store_true', help='Check the view selection without reading payloads')
    cli.add_argument('slices', type=Path, nargs='?', help='Retained .osea files or the original pack directory')
    cli.add_argument('inputs', type=Path, nargs='?')
    args = cli.parse_args()
    if args.check_catalog and (args.slices or args.inputs):
        cli.error('--check-catalog takes only a catalog')
    if not args.check_catalog and not (args.slices and args.inputs):
        cli.error('both the slices and inputs directories are required for repacking')
    catalog = load(args.catalog)
    selected = benchmark_tiles(catalog)
    if args.check_catalog:
        return
    packs = args.inputs / 'packages'
    packs.mkdir(parents=True)
    ids = {row['id'] for row in selected}
    sources = defaultdict(list)
    for path in args.slices.rglob('*.osea'):
        if len(path.stem) >= 3 and path.is_file() and physical(path.stem) in ids:
            sources[physical(path.stem)].append(path)
    assets = {}
    for original in sorted({t['pack'] for t in selected}):
        group = [t for t in selected if t['pack'] == original]
        data = bytearray()
        for tile in group:
            payload = read_slice(tile, sources[tile['id']], args.slices)
            tile['offset'] = len(data)
            data.extend(payload)
        digest = hashlib.sha256(data).hexdigest()
        name = digest + '.pack'
        (packs / name).write_bytes(data)
        asset = catalog['assets'][original]
        assets[name] = dict(asset, bytes=len(data), sha256=digest, url=asset['url'].rsplit('/', 1)[0] + '/' + name)
        for tile in group:
            tile['pack'] = name
    # This reduced catalogue is only for --offline tests. No pack is published,
    # and it leaves out depths, which would need their source headers.
    for tile in selected:
        tile.pop('depth', None)
    subset = {k: catalog[k] for k in ('format', 'schema', 'coveragePolicy', 'bands', 'attribution', 'generation')}
    charts = re.fullmatch(r'(https://.*-v7-)[ns]\d+-[ew]\d+/[^/]+', next(iter(assets.values()))['url'])[1]
    subset.update(tiles=selected, assets=assets,
                  releases={'charts': charts, 'catalog': charts.removesuffix('-v7-') + '-catalog-v7/'})
    (args.inputs / FILE.format('europe')).write_text(json.dumps(subset, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    main()
