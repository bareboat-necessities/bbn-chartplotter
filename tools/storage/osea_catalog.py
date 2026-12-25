"""Read an OSEA 7 catalog, compressed as published or plain, and fill in what it leaves out."""
import json
from pathlib import Path
import subprocess

FILE = '{}-catalog-v7.json.zst'


def load(path):
    data = Path(path).read_bytes()
    if data.startswith(b'\x28\xb5\x2f\xfd'):
        # The command line tool also skips the frame that can hold a signature.
        data = subprocess.run(['zstd', '-dcq'], input=data, stdout=subprocess.PIPE, check=True).stdout
    catalog = json.loads(data)
    if catalog.get('format') != 7 or catalog.get('schema') != 7:
        raise ValueError('expected an OSEA 7 catalog')
    ends = {}
    for tile in catalog['tiles']:
        # Slices lie back to back, and most charts do not reach past their cell.
        offset = tile.setdefault('offset', ends.get(tile['pack'], 0))
        ends[tile['pack']] = offset + tile['length']
        if 'display' not in tile:
            band, west, south = tile['id'].removesuffix('.osea').split('_')
            west, south, size = int(west) / 1e7, int(south) / 1e7, catalog['bands'][int(band[1:]) - 1]['grid']
            tile['display'] = [west, south, west + size, south + size]
    return catalog
