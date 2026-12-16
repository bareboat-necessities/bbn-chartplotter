#!/usr/bin/env python3
"""Isolate the cost of statement reuse without adding a production switch."""
import argparse
import json
from pathlib import Path
from statistics import median
import subprocess
import tempfile


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('build', type=Path)
    cli.add_argument('database', type=Path)
    args = cli.parse_args()
    build = args.build.resolve()
    here = Path(__file__).resolve().parent
    src = here.parents[1] / 'src'
    original = (src / 'charts/feature_store.cpp').read_text()
    if original.count('ReadStatements() : Pool(limit)') != 1:
        raise ValueError('statement constructor changed')
    with tempfile.TemporaryDirectory() as tmp:
        uncached = Path(tmp) / 'uncached'
        modified = Path(tmp) / 'feature_store.cpp'
        modified.write_text(original.replace('ReadStatements() : Pool(limit)', 'ReadStatements() : Pool(0)'))
        libs = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'sqlite3', 'gdal', 'geos',
                                        'proj', 'libzstd'], text=True).split()
        subprocess.run(['c++', '-O3', '-DNDEBUG', '-std=c++20', '-I' + str(src), here / 'read.cpp',
                        modified, '-o', uncached, '-L' + str(build), '-lchart-feature-store', '-lchart-geodesics',
                        '-lchart-feature-attributes', '-lchart-spatial-partition', '-lchart-scheduler',
                        *libs, '-pthread'], check=True)
        sides = [('uncached', uncached), ('reused', build / 'storage-read')]
        timings = {key: [] for key, _ in sides}
        expected = None
        for _ in range(3):
            for side, binary in sides:
                result = json.loads(subprocess.check_output([binary, args.database]))
                check = (result['model'], result['queries'])
                if expected and check != expected:
                    raise ValueError('statement reuse changed results')
                expected = check
                timings[side].append(result)
            sides.reverse()
        print(json.dumps({k: {m: median(t[m] for t in rows) for m in ('get_us', 'inspect_us')}
                          for k, rows in timings.items()}, indent=2))


if __name__ == '__main__':
    main()
