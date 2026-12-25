"""Emit the logical OSEA views used by the feature writer experiment."""
import sys

from osea_catalog import load

for filename in sys.argv[1:]:
    for tile in load(filename)["tiles"]:
        west, south, east, north = tile["display"]
        for offset, count in enumerate(tile["features"]):
            name = tile["id"].removesuffix(".osea")
            key = f"b{int(name[1]) + offset}{name[2:]}"
            print(key, (west + east) / 2, (north + south) / 2, tile["length"] + 128 * count)
