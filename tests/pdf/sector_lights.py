"""Exercise sectored-light portrayal with S-57 node and feature links."""

import argparse
import subprocess
from pathlib import Path

import numpy as np
from osgeo import gdal, ogr


def feature(dataset, layer_name, fields, geometry=None):
    layer = dataset.GetLayerByName(layer_name)
    record = ogr.Feature(layer.GetLayerDefn())
    for name, value in fields.items():
        if isinstance(value, list):
            index = record.GetFieldIndex(name)
            if not value:
                continue
            if isinstance(value[0], str):
                record.SetFieldStringList(index, value)
            else:
                record.SetFieldIntegerList(index, value)
        else:
            record.SetField(name, value)
    if geometry is not None:
        record.SetGeometry(geometry)
    if layer.CreateFeature(record) != ogr.OGRERR_NONE:
        raise RuntimeError(f"Could not encode {layer_name}")


def identifier(fid):
    return f"{540:04X}{fid:08X}{1:04X}"


def spatial_point(dataset, node, longitude, latitude):
    point = ogr.Geometry(ogr.wkbPoint)
    point.AddPoint_2D(longitude, latitude)
    feature(dataset, "IsolatedNode", {"RCNM": 110, "RCID": node, "RVER": 1, "RUIN": 1}, point)


def geographic_record(dataset, name, code, fid, node, fields, members=()):
    feature(dataset, name, {
        "RCID": fid, "PRIM": 1 if node is not None else 255, "GRUP": 2, "OBJL": code, "RVER": 1,
        "AGEN": 540, "FIDN": fid, "FIDS": 1, **fields,
        **({"NAME_RCNM": [110], "NAME_RCID": [node], "ORNT": [255], "USAG": [255], "MASK": [255]}
           if node is not None else {}),
        "LNAM_REFS": [identifier(member) for member in members],
        "FFPT_RIND": [2 if node is not None else 3] * len(members),
    })


def background(dataset):
    ring = [(-70.020, 41.988), (-69.979, 41.988), (-69.979, 42.012), (-70.020, 42.012)]
    first = ogr.Geometry(ogr.wkbPoint)
    first.AddPoint_2D(*ring[0])
    feature(dataset, "ConnectedNode", {"RCID": 1, "RCNM": 120, "RVER": 1, "RUIN": 1}, first)
    edge = ogr.Geometry(ogr.wkbLineString)
    for vertex in ring[1:]:
        edge.AddPoint_2D(*vertex)
    feature(dataset, "Edge", {
        "RCID": 1, "RCNM": 130, "RVER": 1, "RUIN": 1,
        "NAME_RCNM_0": 120, "NAME_RCID_0": 1, "ORNT_0": 255, "USAG_0": 255, "TOPI_0": 1, "MASK_0": 255,
        "NAME_RCNM_1": 120, "NAME_RCID_1": 1, "ORNT_1": 255, "USAG_1": 255, "TOPI_1": 2, "MASK_1": 255,
    }, edge)
    feature(dataset, "DEPARE", {
        "RCID": 1, "PRIM": 3, "GRUP": 1, "OBJL": 42, "RVER": 1, "AGEN": 540, "FIDN": 1, "FIDS": 1,
        "NAME_RCNM": [130], "NAME_RCID": [1], "ORNT": [1], "USAG": [1], "MASK": [2],
        "DRVAL1": 30.0, "DRVAL2": 60.0,
    })


def write_example(path, variant="linked"):
    dataset = ogr.GetDriverByName("S57").CreateDataSource(str(path), options=["S57_CSCL=14000"])
    background(dataset)
    spatial_point(dataset, 1, -70.007, 42.0)
    if variant == "different-node":
        spatial_point(dataset, 2, -70.007, 42.0)
    geographic_record(dataset, "LNDMRK", 74, 10, 1, {"CATLMK": ["17"], "OBJNAM": "Training Light"},
                      (11, 12) if variant != "unrelated" else ())
    for feature_id, first, last, color, light_range, period, node in (
        (11, 305.0, 65.0, "3", 12.0, 6.0, 1),
        (12, 65.0, 175.0, "4", 10.0, 6.0, 2 if variant == "different-node" else 1),
        (13, 215.0, 300.0, "1", 7.0, 12.0, 1),
    ):
        # The white sector is physically independent even at the shared node.
        geographic_record(dataset, "LIGHTS", 75, feature_id, node, {
            "COLOUR": [color], "SECTR1": first, "SECTR2": last, "VALNMR": light_range,
            "LITCHR": 2, "SIGPER": period, "SIGGRP": "(2)",
        })
    if variant == "separate-ranges":
        geographic_record(dataset, "C_AGGR", 400, 20, None, {"OBJNAM": "Range One"}, (10, 11))
        geographic_record(dataset, "C_AGGR", 400, 21, None, {"OBJNAM": "Range Two"}, (10, 12))
    dataset = None


def exported_text(viewer, cache, record):
    pdf = record.with_suffix(".pdf")
    subprocess.run([viewer, "--cache-dir", cache, "--offline", "--enc", record,
                    "--pdf-scale", "14000", "--pdf", pdf], check=True)
    images = subprocess.check_output(["pdfimages", "-list", pdf], text=True)
    if len(images.splitlines()) != 2:
        raise RuntimeError("Sectored lights added raster content to the vector PDF")
    captions = " ".join(subprocess.check_output(["pdftotext", "-layout", pdf, "-"], text=True).split())
    return pdf, captions


def sector_color_masks(pdf):
    prefix = pdf.with_suffix("")
    subprocess.run(["pdftoppm", "-singlefile", "-r", "125", "-png", pdf, prefix], check=True)
    red, green, blue = gdal.Open(str(prefix.with_suffix(".png"))).ReadAsArray()
    return ((red > 200) & (green < 120) & (blue > 80) & (blue < 160),
            (red < 110) & (green > 200) & (blue < 90))


def check_portrayal(viewer, cache, work_dir):
    linked = work_dir / "linked.000"
    for variant in ("linked", "unrelated", "different-node", "separate-ranges"):
        enc = work_dir / f"{variant}.000"
        write_example(enc, variant)
        _, captions = exported_text(viewer, cache, enc)
        if captions.count("Fl(2) RG 6s12/10M") != (variant == "linked"):
            raise RuntimeError(f"Unexpected grouping for {variant}: {captions}")
        expected = ["Fl(2) W 12s7M"]
        if variant != "linked":
            expected.extend(["Fl(2) R 6s12M", "Fl(2) G 6s10M"])
        if any(caption not in captions for caption in expected):
            raise RuntimeError(f"Missing sector captions for {variant}: {captions}")

    # Apart from label placement, the red and green arc ink is unchanged.
    linked_arcs = sector_color_masks(linked.with_suffix(".pdf"))
    unlinked_arcs = sector_color_masks(work_dir / "unrelated.pdf")
    if any(not actual.any() or not np.array_equal(actual, control)
           for actual, control in zip(linked_arcs, unlinked_arcs)):
        raise RuntimeError("Grouping changed the colored sector geometry")
    picked = subprocess.check_output([viewer, "--cache-dir", cache, "--offline", "--enc", linked,
                                      "--feature-info", "LIGHTS"], text=True)
    if any(f"Feature identifier (LNAM): {identifier(fid)}" not in picked for fid in (11, 12, 13)):
        raise RuntimeError("Grouping removed an original sector from feature inspection")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-example", type=Path, metavar="CELL.000")
    parser.add_argument("--check", nargs=3, type=Path, metavar=("VIEWER", "CACHE", "WORK_DIR"))
    args = parser.parse_args()
    gdal.UseExceptions()
    if args.write_example is not None:
        write_example(args.write_example)
    elif args.check is not None:
        check_portrayal(*args.check)
    else:
        parser.error("provide --write-example or --check")


if __name__ == "__main__":
    main()
