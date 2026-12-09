#!/usr/bin/env python3
#
# Copyright (c) 2026 Mikhail Grushinskiy
#
"""Build and check vertical separation grids from the NOAA VDatum web API.

A grid records, at each node of a regular latitude/longitude lattice, the
NAVD88 height of the zero of each supported vertical surface: EGM2008 (the
vertical reference of NOAA ETOPO 2022) and the tidal datum MLLW (the sounding
datum of NOAA ENCs). With z in metres and positive up,

    z_target = z_source + zero_source - zero_target

The chartplotter embeds the grids in data/datum and reads them offline. The
VDatum service is never called while charts are drawn.

    python3 tools/vdatum_grid.py build new-york-bight
    python3 tools/vdatum_grid.py validate data/datum/new-york-bight.vgrid --points 20
    python3 tools/vdatum_grid.py stations data/datum/new-york-bight.vgrid 8518750 8531680

`build` keeps every response in a resumable journal beside the output, so an
interrupted run continues where it stopped. Requests are sequential.
"""

import argparse
from dataclasses import dataclass
import datetime
import json
import math
from pathlib import Path
import random
import sys
import time
import urllib.parse
import urllib.request

API = "https://vdatum.noaa.gov/vdatumweb/api/convert"
STATIONS = "https://api.tidesandcurrents.noaa.gov/mdapi/prod/webapi/stations/{}/datums.json"
FORMAT = "BBN-VERTICAL-SEPARATION-GRID 1"


@dataclass(frozen=True)
class Region:
    name: str
    west: float
    south: float
    east: float
    north: float
    # Tidal surfaces vary over a few kilometres in estuaries. The geoid
    # separation between EGM2008 and NAVD88 varies over tens of kilometres,
    # so it is sampled on every `geodetic_stride`-th node and interpolated.
    spacing: float
    geodetic_stride: int
    title: str


REGIONS = {
    region.name: region for region in (
        Region("massachusetts-bay", -71.30, 41.50, -69.80, 43.00, 1 / 20, 4,
               "Massachusetts Bay, Boston Harbor and Cape Cod Bay"),
        Region("new-york-bight", -74.60, 39.80, -71.80, 41.60, 1 / 20, 4,
               "New York Bight, New York Harbor, western Long Island Sound and the lower Hudson River"),
        Region("frenchman-bay", -68.50, 44.15, -67.95, 44.55, 1 / 30, 4,
               "Frenchman Bay and Mount Desert Island"),
    )
}

SURFACES = {
    # name: (VDatum frame, horizontal frame, geoid parameter, chartplotter identity)
    "egm2008": ("EGM2008", "WGS84_G1674", "egm2008", "EGM2008"),
    "mllw": ("MLLW", "NAD83_2011", None, "S57:12"),
}


def query(surface, longitude, latitude, attempts=4):
    frame, horizontal, geoid, _ = SURFACES[surface]
    parameters = {
        "s_x": f"{longitude:.6f}", "s_y": f"{latitude:.6f}", "s_z": "0",
        "s_h_frame": horizontal, "s_coor": "geo", "s_v_frame": frame, "s_v_unit": "m",
        "s_v_elevation": "height", "t_h_frame": "NAD83_2011", "t_coor": "geo",
        "t_v_frame": "NAVD88", "t_v_unit": "m", "t_v_elevation": "height", "region": "contiguous",
    }
    if geoid:
        parameters["s_v_geoid"] = geoid
    url = API + "?" + urllib.parse.urlencode(parameters)
    for attempt in range(attempts):
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                body = json.load(response)
            break
        except Exception:  # noqa: BLE001 - network errors and malformed bodies retry alike.
            if attempt + 1 == attempts:
                raise
            time.sleep(2 ** attempt)
    if "t_z" not in body:
        raise RuntimeError(f"VDatum refused {surface} at {latitude},{longitude}: {body}")
    value = float(body["t_z"])
    uncertainty = body.get("uncertainty", "")
    try:
        uncertainty = float(uncertainty)
    except ValueError:
        uncertainty = math.nan
    # VDatum reports -999999 outside the coverage of its tidal model.
    if value <= -999990:
        return math.nan, math.nan, body
    return value, uncertainty, body


def lattice(region):
    columns = math.floor((region.east - region.west) / region.spacing + 1e-9) + 1
    rows = math.floor((region.north - region.south) / region.spacing + 1e-9) + 1
    return columns, rows


def node(region, column, row):
    return region.west + column * region.spacing, region.north - row * region.spacing


def build(arguments):
    region = REGIONS[arguments.region]
    output = Path(arguments.output or f"data/datum/{region.name}.vgrid")
    journal_path = output.with_suffix(".journal")
    journal = {}
    if journal_path.exists():
        for line in journal_path.read_text().splitlines():
            entry = json.loads(line)
            journal[(entry["surface"], entry["column"], entry["row"])] = entry
    columns, rows = lattice(region)
    stride = region.geodetic_stride
    wanted = []
    for row in range(rows):
        for column in range(columns):
            wanted.append(("mllw", column, row))
            geodetic_row = row % stride == 0 or row == rows - 1
            geodetic_column = column % stride == 0 or column == columns - 1
            if geodetic_row and geodetic_column:
                wanted.append(("egm2008", column, row))
    missing = [key for key in wanted if key not in journal]
    print(f"{region.name}: {columns}x{rows} nodes, {len(wanted)} queries, {len(missing)} to fetch", flush=True)
    output.parent.mkdir(parents=True, exist_ok=True)
    with journal_path.open("a") as log:
        for index, (surface, column, row) in enumerate(missing, 1):
            longitude, latitude = node(region, column, row)
            value, uncertainty, body = query(surface, longitude, latitude)
            entry = {"surface": surface, "column": column, "row": row, "value": value,
                     "uncertainty": uncertainty, "geoid": body.get("t_v_geoid", "")}
            journal[(surface, column, row)] = entry
            log.write(json.dumps(entry) + "\n")
            log.flush()
            if index % 100 == 0:
                print(f"  {index}/{len(missing)}", flush=True)
            time.sleep(arguments.delay)
    write_grid(region, columns, rows, journal, output)
    print(f"Wrote {output}")


def geodetic_value(region, columns, rows, journal, column, row):
    """Bilinear interpolation of the EGM2008 zero between sampled geodetic nodes."""
    stride = region.geodetic_stride
    sampled_columns = sorted({c for c in range(columns) if c % stride == 0} | {columns - 1})
    sampled_rows = sorted({r for r in range(rows) if r % stride == 0} | {rows - 1})

    def bracket(values, x):
        for low, high in zip(values, values[1:]):
            if low <= x <= high:
                return low, high
        return values[-1], values[-1]

    c0, c1 = bracket(sampled_columns, column)
    r0, r1 = bracket(sampled_rows, row)
    fx = 0.0 if c1 == c0 else (column - c0) / (c1 - c0)
    fy = 0.0 if r1 == r0 else (row - r0) / (r1 - r0)
    total = weight = 0.0
    for c, r, w in ((c0, r0, (1 - fx) * (1 - fy)), (c1, r0, fx * (1 - fy)),
                    (c0, r1, (1 - fx) * fy), (c1, r1, fx * fy)):
        value = journal[("egm2008", c, r)]["value"]
        if w > 0 and math.isfinite(value):
            total += w * value
            weight += w
    return total / weight if weight > 0 else math.nan


def number(value):
    return "nan" if not math.isfinite(value) else f"{value:.4f}"


def write_grid(region, columns, rows, journal, output):
    geoids = sorted({entry["geoid"] for entry in journal.values() if entry["geoid"]})
    lines = [
        FORMAT,
        f"name {region.name}",
        f"title {region.title}",
        "model NOAA VDatum web API, region contiguous, NAD83(2011) and WGS 84 (G1674) horizontal frames",
        f"model-version vdatumweb-api geoid={'+'.join(geoids) or 'unknown'} "
        f"fetched={datetime.date.today().isoformat()}",
        "pivot NAVD88",
        # The extent of the outermost nodes, which may stop short of the region.
        f"west {region.west:.6f}",
        f"south {region.north - (rows - 1) * region.spacing:.6f}",
        f"east {region.west + (columns - 1) * region.spacing:.6f}",
        f"north {region.north:.6f}",
        f"columns {columns}",
        f"rows {rows}",
        "surface egm2008 EGM2008 geodetic",
        "surface mllw S57:12 tidal",
        "# Each node row lists, per surface in order, the NAVD88 height (m) of the",
        "# surface's zero and its uncertainty (m). nan marks no VDatum result:",
        "# the node lies outside the tidal model, or the uncertainty is unknown.",
        "# The EGM2008 zero is interpolated from every "
        f"{region.geodetic_stride}th node in each direction.",
        "data",
    ]
    for row in range(rows):
        for column in range(columns):
            tidal = journal[("mllw", column, row)]
            egm = geodetic_value(region, columns, rows, journal, column, row)
            egm_uncertainty = math.nan
            if ("egm2008", column, row) in journal:
                egm_uncertainty = journal[("egm2008", column, row)]["uncertainty"]
            lines.append(" ".join((number(egm), number(egm_uncertainty),
                                   number(tidal["value"]), number(tidal["uncertainty"]))))
    output.write_text("\n".join(lines) + "\n")


def read_grid(path):
    header, values = {}, []
    surfaces = []
    data = False
    for line in Path(path).read_text().splitlines():
        if data:
            values.append([float(item) for item in line.split()])
        elif line == "data":
            data = True
        elif line.startswith("surface "):
            surfaces.append(line.split()[1])
        elif line and not line.startswith("#") and " " in line:
            key, value = line.split(" ", 1)
            header[key] = value
    columns, rows = int(header["columns"]), int(header["rows"])
    west, north = float(header["west"]), float(header["north"])
    spacing = (float(header["east"]) - west) / (columns - 1)
    return header, surfaces, values, columns, rows, west, north, spacing


def interpolate(grid, surface_index, longitude, latitude):
    _, _, values, columns, rows, west, north, spacing = grid
    x = (longitude - west) / spacing
    y = (north - latitude) / spacing
    c0, r0 = min(int(x), columns - 2), min(int(y), rows - 2)
    fx, fy = x - c0, y - r0
    total = weight = 0.0
    for c, r, w in ((c0, r0, (1 - fx) * (1 - fy)), (c0 + 1, r0, fx * (1 - fy)),
                    (c0, r0 + 1, (1 - fx) * fy), (c0 + 1, r0 + 1, fx * fy)):
        value = values[r * columns + c][surface_index * 2]
        if math.isfinite(value):
            total += w * value
            weight += w
    return total / weight if weight > 0 else math.nan, weight


def validate(arguments):
    """Compare interpolated grid values with direct VDatum results at random water points."""
    grid = read_grid(arguments.grid)
    header = grid[0]
    rng = random.Random(arguments.seed)
    errors = []
    tries = 0
    while len(errors) < arguments.points and tries < arguments.points * 20:
        tries += 1
        longitude = rng.uniform(float(header["west"]), float(header["east"]))
        latitude = rng.uniform(float(header["south"]), float(header["north"]))
        expected, uncertainty, _ = query("mllw", longitude, latitude)
        predicted, weight = interpolate(grid, 1, longitude, latitude)
        if not math.isfinite(expected) or weight < 0.999:
            continue
        egm_expected, _, _ = query("egm2008", longitude, latitude)
        egm_predicted, _ = interpolate(grid, 0, longitude, latitude)
        errors.append((longitude, latitude, predicted - expected, egm_predicted - egm_expected, uncertainty))
        print(f"{latitude:9.5f} {longitude:10.5f} MLLW zero {expected:7.3f} grid {predicted:7.3f} "
              f"error {predicted - expected:+.3f} (VDatum uncertainty {uncertainty:.3f}); "
              f"EGM2008 zero error {egm_predicted - egm_expected:+.3f}", flush=True)
        time.sleep(arguments.delay)
    if errors:
        tidal = [abs(item[2]) for item in errors]
        geodetic = [abs(item[3]) for item in errors]
        print(f"{len(errors)} water points: MLLW max |error| {max(tidal):.3f} m, "
              f"RMS {math.sqrt(sum(e * e for e in tidal) / len(tidal)):.3f} m; "
              f"EGM2008 max |error| {max(geodetic):.3f} m")


def stations(arguments):
    """Compare the grid with NOAA CO-OPS published station datums, an independent reference."""
    grid = read_grid(arguments.grid)
    for station in arguments.stations:
        with urllib.request.urlopen(STATIONS.format(station) + "?units=metric", timeout=60) as response:
            body = json.load(response)
        datums = {item["name"]: item["value"] for item in body.get("datums", [])}
        with urllib.request.urlopen(
                f"https://api.tidesandcurrents.noaa.gov/mdapi/prod/webapi/stations/{station}.json",
                timeout=60) as response:
            info = json.load(response)["stations"][0]
        if "MLLW" not in datums or "NAVD88" not in datums:
            print(f"{station}: no published MLLW and NAVD88 relationship")
            continue
        published = datums["MLLW"] - datums["NAVD88"]
        predicted, weight = interpolate(grid, 1, info["lng"], info["lat"])
        print(f"{station} {info['name']}: CO-OPS MLLW zero {published:+.3f} m NAVD88, "
              f"grid {predicted:+.3f} m ({'all nodes in the tidal model' if weight > 0.999 else 'continued'}), "
              f"difference {predicted - published:+.3f} m (epoch {body.get('epoch', 'unknown')})")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    build_parser = commands.add_parser("build")
    build_parser.add_argument("region", choices=sorted(REGIONS))
    build_parser.add_argument("--output")
    build_parser.add_argument("--delay", type=float, default=0.05, help="Pause between requests in seconds")
    validate_parser = commands.add_parser("validate")
    validate_parser.add_argument("grid")
    validate_parser.add_argument("--points", type=int, default=20)
    validate_parser.add_argument("--seed", type=int, default=1)
    validate_parser.add_argument("--delay", type=float, default=0.05)
    station_parser = commands.add_parser("stations")
    station_parser.add_argument("grid")
    station_parser.add_argument("stations", nargs="+")
    arguments = parser.parse_args()
    {"build": build, "validate": validate, "stations": stations}[arguments.command](arguments)


if __name__ == "__main__":
    sys.exit(main())
