"""Write a small S-57 magnetic variation fixture and exercise paper export."""

import argparse
import subprocess
from pathlib import Path

from osgeo import gdal, ogr

from shallow_pattern import create_feature


PAPER_LABELS = ("4°15′W (8′E) [2018]", "1°30′E (3.25′W) [2023]", "8°15′E")
HIDDEN_LABEL = "11°45′E"


def write_example(path):
    dataset = ogr.GetDriverByName("S57").CreateDataSource(str(path), options=["S57_CSCL=14000"])
    contours = (
        (-4.25, 42.010, {"RYRMGV": "2018", "VALACM": 8.0}),
        (1.5, 42.019, {"RYRMGV": "2023", "VALACM": -3.25}),
        (8.25, 42.028, {}),
        (11.75, 42.037, {"SCAMIN": 5000}),
    )
    for index, (variation, latitude, attributes) in enumerate(contours, start=1):
        first, last = index * 2 - 1, index * 2
        for identifier, x, y in ((first, -70.025, latitude), (last, -69.975, latitude + 0.006)):
            node = ogr.Geometry(ogr.wkbPoint)
            node.AddPoint_2D(x, y)
            create_feature(dataset, "ConnectedNode", {"RCNM": 120, "RCID": identifier, "RVER": 1, "RUIN": 1}, node)
        edge = ogr.Geometry(ogr.wkbLineString)
        for dx, dy in ((0.012, -0.002), (0.026, -0.001), (0.039, 0.002)):
            edge.AddPoint_2D(-70.025 + dx, latitude + dy)
        create_feature(dataset, "Edge", {
            "RCNM": 130, "RCID": index, "RVER": 1, "RUIN": 1,
            "NAME_RCNM_0": 120, "NAME_RCID_0": first,
            "ORNT_0": 255, "USAG_0": 255, "TOPI_0": 1, "MASK_0": 255,
            "NAME_RCNM_1": 120, "NAME_RCID_1": last,
            "ORNT_1": 255, "USAG_1": 255, "TOPI_1": 2, "MASK_1": 255,
        }, edge)
        create_feature(dataset, "MAGVAR", {
            "RCID": index, "PRIM": 2, "GRUP": 2, "OBJL": 81, "RVER": 1,
            "FIDN": index, "FIDS": 1, "AGEN": 540,
            "NAME_RCNM": [130], "NAME_RCID": [index], "ORNT": [1], "USAG": [1], "MASK": [2],
            "VALMAG": variation, **attributes,
        })
    dataset = None


def export(viewer, cache, cell, layout):
    pdf = cell.with_name(f"isogonic-{layout}.pdf")
    subprocess.run([
        viewer, "--cache-dir", cache, "--offline", "--enc", cell, "--pdf-layout", layout,
        "--pdf-scale", "14000", "--pdf", pdf,
    ], check=True)
    images = subprocess.check_output(["pdfimages", "-list", pdf], text=True)
    if len(images.splitlines()) != 2:
        raise RuntimeError(f"{pdf.name} embedded an image")
    text = subprocess.check_output(["pdftotext", "-raw", "-enc", "UTF-8", pdf, "-"], text=True, encoding="utf-8")
    return "".join(text.split())


def check_isogonics(viewer, cache, work_dir):
    cell = work_dir / "TESTISOG.000"
    write_example(cell)
    paper = export(viewer, cache, cell, "paper")
    for label in PAPER_LABELS:
        if paper.count("".join(label.split())) < 2:
            raise RuntimeError(f"Paper MAGVAR line lacks repeated vector text {label!r}")
    if HIDDEN_LABEL in paper or "varn" in paper.lower():
        raise RuntimeError("Paper MAGVAR output contains a scale-filtered or duplicate ECDIS annotation")
    chart = export(viewer, cache, cell, "chart")
    if "varn" not in chart.lower() or any("".join(label.split()) in chart for label in PAPER_LABELS):
        raise RuntimeError("Paper MAGVAR labels leaked into the default ECDIS PDF")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-example", type=Path, metavar="CELL")
    parser.add_argument("test", type=Path, nargs="*", metavar="VIEWER CACHE OUTPUT")
    arguments = parser.parse_args()
    gdal.UseExceptions()
    if arguments.write_example and not arguments.test:
        write_example(arguments.write_example)
    elif not arguments.write_example and len(arguments.test) == 3:
        check_isogonics(*arguments.test)
    else:
        parser.error("supply --write-example CELL or VIEWER CACHE OUTPUT")


if __name__ == "__main__":
    main()
