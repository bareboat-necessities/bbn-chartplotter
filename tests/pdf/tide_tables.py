"""Write illustrative station, tidal stream and marina data for the paper PDF."""

import argparse
import csv
from pathlib import Path

from osgeo import gdal, ogr

from shallow_pattern import create_feature


def write_example(cell, stations):
    if cell.exists() or stations.exists() or cell.resolve() == stations.resolve():
        raise ValueError("Specify two distinct, new tide-table fixture files")

    gdal.UseExceptions()
    gdal.SetConfigOption("OGR_S57_OPTIONS", "RETURN_PRIMITIVES=ON,RETURN_LINKAGES=ON")
    dataset = ogr.GetDriverByName("S57").CreateDataSource(str(cell), options=[
        "S57_CSCL=14000", "S57_HDAT=2", "S57_VDAT=16", "S57_SDAT=12",
        "S57_COMT=Illustrative chart data",
    ])
    for index, (acronym, code, longitude, latitude, attributes) in enumerate((
        ("TS_PAD", 138, -70.4740, 40.1790, {
            "OBJNAM": "Example Bay stream",
            "TS_TSP": ("1234,Example Bay,LW,014,1.4,030,2.1,045,2.2,045,1.7,048,1.6,049,0.5,"
                       ",0.0,,,352,0.8,354,1.5,350,2.2,351,2.1,349,1.7"),
            "INFORM": "Neaps",
        }),
        ("SMCFAC", 128, -70.4516, 40.1922, {
            "OBJNAM": "Example Marina",
            "CATSCF": [1, 8, 11, 15, 26],
        }),
        ("CTNARE", 27, -70.4622, 40.1792, {
            "INFORM": "Illustrative caution area. Consult the local port notice.",
            "TXTDSC": "CAUTION.TXT",
        }),
    ), start=1):
        position = ogr.Geometry(ogr.wkbPoint)
        position.AddPoint_2D(longitude, latitude)
        create_feature(dataset, "IsolatedNode", {"RCNM": 110, "RCID": index, "RVER": 1, "RUIN": 1}, position)
        create_feature(dataset, acronym, {
            "RCID": index, "PRIM": 1, "GRUP": 2, "OBJL": code, "RVER": 1,
            "FIDN": index, "FIDS": 1, "AGEN": 540,
            "NAME_RCNM": [110], "NAME_RCID": [index], "ORNT": [255], "USAG": [255], "MASK": [255],
            **attributes,
        })
    dataset = None

    with stations.open("x", encoding="utf-8", newline="") as output:
        csv.writer(output, lineterminator="\n").writerows((
            ("station", "latitude", "longitude", "datum", "units", "mhhw", "mhw", "mlw"),
            ("Example Bay, East Wharf", "40.1822", "-70.4516", "Mean lower low water", "m", "1.12", "0.96", "-0.06"),
            ("Example Bay, West Channel", "40.1951", "-70.4793", "Mean lower low water", "m", "1.08", "0.91", ""),
            ("Example Inlet, South Pier", "40.2046", "-70.4622", "Mean lower low water", "m", "0.92", "0.81", "0.04"),
        ))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-example", nargs=2, type=Path, metavar=("CELL.000", "STATIONS.csv"), required=True)
    args = parser.parse_args()
    write_example(*args.write_example)


if __name__ == "__main__":
    main()
