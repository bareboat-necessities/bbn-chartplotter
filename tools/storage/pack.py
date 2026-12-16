#!/usr/bin/env python3
"""Pin the benchmark OSEA views without depending on mutable regional releases."""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path

from prepare import CELLS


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
    cli.add_argument('slices', type=Path, help='Retained .osea files or the original pack directory')
    cli.add_argument('inputs', type=Path)
    args = cli.parse_args()
    catalog = json.loads(args.catalog.read_text())
    packs = args.inputs / 'packages'
    packs.mkdir(parents=True)
    def physical(name):
        return ('b4' + name[2:] if name[1] in '56' else name) + '.osea'
    ids = {physical(name) for name in CELLS}
    selected = [row for row in catalog['tiles'] if row['id'] in ids]
    if {row['id'] for row in selected} != ids:
        raise ValueError('catalog is missing benchmark cells')
    views = {'b' + str(int(row['id'][1]) + i) + row['id'][2:-5]
             for row in selected for i in range(len(row['features']))}
    if not set(CELLS) <= views:
        raise ValueError('catalog is missing benchmark views')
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
    # This reduced catalogue is only for --offline tests. No pack is published.
    subset = {k: catalog[k] for k in ('format', 'schema', 'bands', 'attribution', 'generation')}
    subset.update(tiles=selected, assets=assets)
    (args.inputs / 'europe-catalog-v4.json').write_text(json.dumps(subset, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    main()
