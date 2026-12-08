"""Encode small fog, virtual-AIS and IALA training cells for the PDF plates."""

import argparse
from pathlib import Path

from osgeo import gdal, ogr

from sector_lights import background, geographic_record, spatial_point


def write_services(dataset):
    records = (
        ("FOGSIG", 58, -70.014, 42.005,
         {"CATFOG": 3, "SIGGRP": "(N)", "SIGPER": 60.0, "VALMXR": 2.5}),
        ("FOGSIG", 58, -70.000, 42.005, {"CATFOG": 7, "SIGGEN": 2}),
        ("FOGSIG", 58, -69.985, 42.005, {"CATFOG": 10, "SIGGRP": "(1)", "SIGPER": 15.0}),
        ("FOGSIG", 58, -69.985, 42.005, {"CATFOG": 8, "SIGGEN": 2}),
        ("PILBOP", 91, -70.011, 42.000, {"CATPIL": 2, "OBJNAM": "Helicopter pilot"}),
        ("PILBOP", 91, -69.992, 42.000, {"CATPIL": 1, "OBJNAM": "Pilot boat"}),
        ("NEWOBJ", 163, -70.014, 41.995, {"CLSNAM": "Virtual AtoN, North Cardinal"}),
        ("NEWOBJ", 163, -70.000, 41.995, {"CLSNAM": "Virtual AtoN, Safe Water"}),
        ("NEWOBJ", 163, -69.985, 41.995, {"CLSNAM": "Virtual AtoN, Wreck Marking"}),
        ("RTPBCN", 103, -69.983, 42.000, {"CATRTB": 2, "SIGGRP": "(D)"}),
    )
    for node, (acronym, code, longitude, latitude, values) in enumerate(records, start=2):
        spatial_point(dataset, node, longitude, latitude)
        geographic_record(dataset, acronym, code, node, node, values)


def write_lateral(dataset):
    # Source colours reverse by region while port and starboard shapes stay the same.
    for system, latitude, port, starboard, region in (
        (1, 42.005, 3, 4, "A"),
        (2, 41.995, 4, 3, "B"),
    ):
        remarks = (
            (-70.015, 1, 2, [port], f"{region} Port hand"),
            (-70.005, 2, 1, [starboard], f"{region} Starboard hand"),
            (-69.995, 3, 2, [port, starboard, port], f"{region} Preferred to starboard"),
            (-69.985, 4, 1, [starboard, port, starboard], f"{region} Preferred to port"),
        )
        for offset, (longitude, category, shape, colours, label) in enumerate(remarks, start=1):
            node = 10 * system + offset
            spatial_point(dataset, node, longitude, latitude)
            values = {"MARSYS": system, "CATLAM": category, "BOYSHP": shape, "OBJNAM": label,
                      "COLOUR": [str(colour) for colour in colours]}
            if len(colours) > 1:
                values["COLPAT"] = ["1"]
            geographic_record(dataset, "BOYLAT", 17, node, node, values)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("services", "lateral"))
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    gdal.UseExceptions()
    dataset = ogr.GetDriverByName("S57").CreateDataSource(str(args.output), options=["S57_CSCL=14000"])
    background(dataset)
    render = write_services if args.kind == "services" else write_lateral
    render(dataset)
    dataset = None


if __name__ == "__main__":
    main()
