"""Package BBN's native synthetic S-57 fixture, once, on Linux amd64."""
import hashlib
import json
import os
from pathlib import Path
import platform
import sys

if platform.system() != 'Linux' or platform.machine() != 'x86_64':
    raise RuntimeError("The reference pack must originate on Linux amd64")
writer = Path(sys.argv[1]).resolve()
sys.path.insert(0, str(writer / 'tools'))
from package import build

root = Path(sys.argv[2]).resolve()
out = Path(sys.argv[3]).resolve()
# Only the installed cells belong in this fixture. The producer also creates
# temporary uncompressed .000 inputs, leases and staging locks.
for path in root.rglob('*'):
    if path.is_file() and path.suffix in {'.000', '.lease', '.lock'}:
        path.unlink()
if len(list(root.rglob('*.mesh'))) != 127:
    raise RuntimeError('The complete synthetic fixture must contain 127 meshes')
catalog = json.loads((writer / 'regions/catalog.json').read_bytes())
meta = next(p for p in catalog['packs'] if p['id'] == 'noaa-east')
meta.update(revision='ci-1', generator=os.environ['GITHUB_SHA'], compatibility='bbn-cache-1',
            sources={'synthetic': 'feature-store-tests'}, attribution='Generated test cells only',
            feature_schema=11, inventory_schema=5, chart_count=127, mesh_format='enc-pages-16',
            safety_profile=dict(shallow_contour=5, safety_depth=30, safety_contour=30, deep_contour=30))
manifest = build(root, meta, out, level=6, limit=8192)
if len(manifest['volumes']) < 2:
    raise RuntimeError('Expected a multipart pack')
digest = hashlib.sha256((out / 'noaa-east.manifest.json').read_bytes()).hexdigest()
print('manifest SHA-256', digest, 'files', manifest['file_count'], 'bytes',
      manifest['compressed_size'], 'installed', manifest['installed_size'])
for part in manifest['volumes']:
    print(part['name'], part['sha256'])
with open(os.environ['GITHUB_OUTPUT'], 'a') as output:
    print('digest=' + digest, file=output)
