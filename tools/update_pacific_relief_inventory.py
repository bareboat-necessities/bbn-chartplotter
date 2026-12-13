#!/usr/bin/env python3
"""Print the footprint of Digital Earth Pacific's fixed 0-0-1 COG release.

Run from the repository root:
    python3 tools/update_pacific_relief_inventory.py > src/relief/pacific_relief_inventory.inc
"""

from collections import defaultdict
import re
from urllib.parse import urlencode
from urllib.request import urlopen
import xml.etree.ElementTree as ET


HOST = "https://dep-public-data.s3.us-west-2.amazonaws.com/"
PREFIX = "dep_s2_sdb/0-0-1/"
PATTERN = re.compile(
    rf"{re.escape(PREFIX)}(\d{{3}})/(\d{{3}})/2024-07/2024-12/dep_s2_sdb_\1_\2_2024-07/2024-12"
    r"(?:(?:_(count|depth|mean|stdev)\.tif)|(?:\.stac-item\.json))"
)


def published_tiles():
    query = {"list-type": 2, "prefix": PREFIX, "max-keys": 1000}
    tiles = defaultdict(set)
    for _ in range(4):
        with urlopen(f"{HOST}?{urlencode(query)}", timeout=30) as response:
            data = response.read(512 * 1024 + 1)
        if len(data) > 512 * 1024:
            raise ValueError("Digital Earth Pacific inventory page exceeds 512 KiB")
        document = ET.fromstring(data)
        for entry in document.findall("{*}Contents"):
            key = entry.findtext("{*}Key")
            match = PATTERN.fullmatch(key or "")
            if not match:
                raise ValueError(f"Unexpected Digital Earth Pacific key {key!r}")
            column, row = map(int, match.group(1, 2))
            if not (9 <= column <= 130 and 8 <= row <= 69):
                raise ValueError(f"Tile outside the published grid index {column}/{row}")
            tiles[column, row].add(match.group(3) or "item")
        if document.findtext("{*}IsTruncated") == "false":
            if len(tiles) != 499 or any(len(assets) != 5 for assets in tiles.values()):
                raise ValueError("Digital Earth Pacific 0-0-1 tiles or assets differ from the recorded release")
            return tiles
        token = document.findtext("{*}NextContinuationToken")
        if not token or token == query.get("continuation-token"):
            raise ValueError("Digital Earth Pacific inventory pagination did not advance")
        query["continuation-token"] = token
    raise ValueError("Digital Earth Pacific inventory exceeded four pages")


def main():
    masks = [0] * 122
    for column, row in published_tiles():
        masks[column - 9] |= 1 << (row - 8)

    print("// Generated from the Digital Earth Pacific 0-0-1 S3 inventory.")
    print("// Update with tools/update_pacific_relief_inventory.py.")
    for offset in range(0, len(masks), 4):
        values = [f"0x{mask:016x}ULL" if mask else "0" for mask in masks[offset:offset + 4]]
        print("    " + ", ".join(values) + ",")


if __name__ == "__main__":
    main()
