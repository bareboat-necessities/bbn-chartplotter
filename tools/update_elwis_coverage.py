#!/usr/bin/env python3
"""Generate the ELWIS discovery index from a saved Atom feed and matching ZIPs.

The tool performs no downloads. It emits catalogue bounds and chart release
metadata only. Use the feed and waterway ZIPs supplied by ELWIS under GeoNutzV.
"""

import argparse
import datetime
import itertools
from pathlib import Path, PurePosixPath
import re
import stat
import xml.etree.ElementTree as etree
import zipfile


ATOM = "{http://www.w3.org/2005/Atom}"
PREFIX = "https://www.elwis.de/DE/dynamisch/IENC/File:"
PACKAGE = re.compile(r"WW[0-9]+_[0-9]{4}-[0-9]{2}-[0-9]{2}_[0-9]+_[0-9]+\.zip")
CELL = re.compile(r"[A-Z0-9]{8}")


def exchange_records(stream):
    """Yield the fields in one ISO 8211 data record at a time."""
    while leader := stream.read(24):
        if len(leader) != 24:
            raise ValueError("truncated ISO 8211 record leader")
        length = int(leader[:5])
        base = int(leader[12:17])
        tag_width, length_width, offset_width = (int(chr(leader[i])) for i in (23, 20, 21))
        width = tag_width + length_width + offset_width
        if not 24 < base <= length or min(tag_width, length_width, offset_width) == 0 or (base - 25) % width:
            raise ValueError("invalid ISO 8211 directory")
        record = leader + stream.read(length - 24)
        if len(record) != length or record[base - 1] != 0x1E:
            raise ValueError("truncated ISO 8211 record")
        if leader[6:7] == b"L":
            continue
        fields = {}
        for entry in range(24, base - 1, width):
            tag_end = entry + tag_width
            len_end = tag_end + length_width
            start = base + int(record[len_end:entry + width])
            end = start + int(record[tag_end:len_end])
            if not start < end <= length or record[end - 1] != 0x1E:
                raise ValueError("invalid ISO 8211 field")
            fields[record[entry:tag_end]] = record[start:end - 1]
        yield fields


def catalogue(source):
    result = {}
    for record in exchange_records(source):
        directory = record[b"CATD"][12:].split(b"\x1f")
        path = PurePosixPath(directory[0].decode("ascii").replace("\\", "/"))
        if path.suffix != ".000":
            continue
        south, west, north, east = map(float, (directory[3][3:], *directory[4:7]))
        if not -90 <= south < north <= 90 or not -180 <= west < east <= 180 or path.stem in result:
            raise ValueError(f"invalid or duplicate chart envelope: {path}")
        result[path.stem] = (west, south, east, north), int(directory[7], 16)
    return result


def chart_header(source, member):
    identification = parameter = None
    for record in itertools.islice(exchange_records(source), 16):
        identification = record.get(b"DSID", identification)
        parameter = record.get(b"DSPM", parameter)
        if identification is not None and parameter is not None:
            break
    if not identification or not parameter or len(parameter) < 12:
        raise ValueError(f"missing chart metadata: {member}")
    name, edition, update, dates, profile, encoder = identification[7:].split(b"\x1f", 5)
    if name.decode() != member or not edition.isdigit() or update != b"0" or profile != b"2.4":
        raise ValueError(f"expected a complete Inland ENC 2.4 base: {member}")
    issued = datetime.datetime.strptime(dates[8:16].decode(), "%Y%m%d").date()
    scale = int.from_bytes(parameter[8:12], "little")
    usage = identification[6]
    agency = int.from_bytes(encoder[1:3], "little")
    if not scale or not usage or len(encoder) < 3 or agency not in (180, 7984, 40865):
        raise ValueError(f"invalid scale, usage, or unverified producer: {member}")
    return int(edition), usage, scale, issued, agency


def package_rows(path):
    compressed_bytes = path.stat().st_size
    if compressed_bytes > 32 * 1024**2:
        raise ValueError(f"waterway package exceeds byte limit: {path.name}")
    with zipfile.ZipFile(path) as archive:
        members = archive.infolist()
        if len(members) > 4096 or sum(m.file_size for m in members) > 512 * 1024**2:
            raise ValueError(f"waterway package exceeds expanded limits: {path.name}")
        if len({m.filename for m in members}) != len(members):
            raise ValueError(f"duplicate ZIP member: {path.name}")
        manifests = []
        bases = {}
        for member in members:
            name = PurePosixPath(member.filename)
            if name.is_absolute() or ".." in name.parts or stat.S_ISLNK(member.external_attr >> 16):
                raise ValueError(f"unsafe ZIP member: {member.filename}")
            if name.name == "CATALOG.031":
                manifests.append(member)
            if name.suffix == ".000":
                if name.stem in bases or not CELL.fullmatch(name.stem):
                    raise ValueError(f"invalid or duplicate chart member: {name}")
                bases[name.stem] = member
        if len(manifests) != 1 or not bases or manifests[0].file_size > 4 * 1024**2:
            raise ValueError(f"expected one bounded exchange-set catalogue: {path.name}")
        if any(re.fullmatch(r"\.[0-9]{3}", PurePosixPath(m.filename).suffix) and
               PurePosixPath(m.filename).stem in bases and not m.filename.endswith(".000") for m in members):
            raise ValueError(f"waterway package now contains separate updates: {path.name}")
        with archive.open(manifests[0]) as source:
            coverage = catalogue(source)
        if set(bases) != set(coverage):
            raise ValueError(f"chart member directory disagrees with exchange set: {path.name}")
        for cell, member in sorted(bases.items()):
            bounds, checksum = coverage[cell]
            if member.CRC != checksum:
                raise ValueError(f"chart checksum disagrees with exchange set: {member.filename}")
            with archive.open(member) as source:
                edition, usage, scale, issued, agency = chart_header(source, PurePosixPath(member.filename).name)
            coords = ", ".join(f"{coord:.7f}".rstrip("0").rstrip(".") for coord in bounds)
            yield cell, (f'    {{"{path.stem}", "{cell}", {{{coords}}}, '
                         f'{edition}, {usage}, {scale}, "{issued}", {compressed_bytes}, {agency}}},')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("feed", type=Path)
    parser.add_argument("package_directory", type=Path)
    args = parser.parse_args()
    if args.feed.stat().st_size > 2 * 1024**2:
        raise ValueError("Atom feed exceeds byte limit")
    feed = etree.parse(args.feed).getroot()
    versions = set()
    waters = set()
    for entry in feed.findall(ATOM + "entry"):
        url = entry.findtext(ATOM + "id", "")
        version = url.removeprefix(PREFIX)
        waterway = version.partition("_")[0]
        if not url.startswith(PREFIX) or not PACKAGE.fullmatch(version) or waterway in waters:
            raise ValueError(f"invalid or duplicate Atom package: {url}")
        versions.add(version)
        waters.add(waterway)
    if feed.tag != ATOM + "feed" or not 0 < len(versions) <= 256:
        raise ValueError("invalid ELWIS Atom feed")

    rows = []
    cells = set()
    for version in sorted(versions):
        for cell, row in package_rows(args.package_directory / version):
            if cell in cells:
                raise ValueError(f"chart is listed in multiple waterway packages: {cell}")
            cells.add(cell)
            rows.append(row)
    print("// Generated using tools/update_elwis_coverage.py and ELWIS package metadata.")
    print("// Source: Wasserstraßen- und Schifffahrtsverwaltung des Bundes (GeoNutzV).")
    print("// Bounds from CATALOG.031; chart release, usage and producer from DSID/DSPM.")
    print("\n".join(rows))


if __name__ == "__main__":
    main()
