import subprocess
import sys
from pathlib import Path

import numpy as np
from osgeo import gdal, ogr


def create_feature(dataset, name, fields, geometry=None):
    layer = dataset.GetLayerByName(name)
    feature = ogr.Feature(layer.GetLayerDefn())
    for field, value in fields.items():
        if isinstance(value, list):
            feature.SetFieldIntegerList(feature.GetFieldIndex(field), value)
        else:
            feature.SetField(field, value)
    if geometry is not None:
        feature.SetGeometry(geometry)
    if layer.CreateFeature(feature) != 0:
        raise RuntimeError(f"Could not write synthetic S-57 feature {name}")


def write_depth_area(path):
    # Use genuine S-57 edge topology. The outer ring has an oblique boundary,
    # and the second ring is marked as interior usage in the feature pointers.
    dataset = ogr.GetDriverByName("S57").CreateDataSource(str(path), options=["S57_CSCL=14000"])
    rings = [
        [(-70.01, 42.000), (-69.99, 42.000), (-69.99, 42.012),
         (-69.997, 42.016), (-70.01, 42.009)],
        [(-70.004, 42.004), (-70.004, 42.009), (-69.998, 42.009), (-69.998, 42.004)],
    ]
    for identifier, ring in enumerate(rings, start=1):
        node = ogr.Geometry(ogr.wkbPoint)
        node.AddPoint_2D(*ring[0])
        primitive = {"RCID": identifier, "RVER": 1, "RUIN": 1}
        create_feature(dataset, "ConnectedNode", {**primitive, "RCNM": 120}, node)

        edge = ogr.Geometry(ogr.wkbLineString)
        for vertex in ring[1:]:
            edge.AddPoint_2D(*vertex)
        create_feature(dataset, "Edge", {
            **primitive, "RCNM": 130,
            "NAME_RCNM_0": 120, "NAME_RCID_0": identifier,
            "ORNT_0": 255, "USAG_0": 255, "TOPI_0": 1, "MASK_0": 255,
            "NAME_RCNM_1": 120, "NAME_RCID_1": identifier,
            "ORNT_1": 255, "USAG_1": 255, "TOPI_1": 2, "MASK_1": 255,
        }, edge)

    create_feature(dataset, "DEPARE", {
        "RCID": 1, "PRIM": 3, "GRUP": 1, "OBJL": 42, "RVER": 1,
        "FIDN": 1, "FIDS": 1, "AGEN": 540,
        "NAME_RCNM": [130, 130], "NAME_RCID": [1, 2], "ORNT": [1, 1],
        "USAG": [1, 2], "MASK": [2, 2], "DRVAL1": 2.0, "DRVAL2": 5.0,
    })
    dataset = None


def render(viewer, cache, enc, pattern):
    output = enc.with_name(f"shallow-pattern-{pattern}")
    pdf = output.with_suffix(".pdf")
    subprocess.run([
        viewer, "--cache-dir", cache, "--offline", "--enc", enc,
        "--shallow-pattern", pattern, "--pdf-scale", "14000", "--pdf", pdf,
    ], check=True)
    subprocess.run(["pdftoppm", "-singlefile", "-scale-to", "700", pdf, output], check=True)
    image = gdal.Open(output.with_suffix(".ppm"))
    return image.ReadAsArray()


def check_pattern(before, after):
    if before.shape != after.shape:
        raise RuntimeError("Shallow-pattern setting changed the chart extent")
    changed = np.any(before != after, axis=0)
    if not changed.any():
        raise RuntimeError("Shallow pattern did not render on the synthetic depth area")

    background = np.all(before == before[:, :1, :1], axis=0)
    height, width = background.shape
    hole = np.s_[height * 54 // 100:height * 64 // 100, width * 36 // 100:width * 52 // 100]
    if not background[hole].all():
        raise RuntimeError("Synthetic depth-area hole is missing from the baseline render")

    # Permit raster antialiasing on the geometric boundary, but never ink in
    # the hole or in No Data pixels safely separated from any fill edge.
    padded = np.pad(background, 2, constant_values=True)
    clear = np.logical_and.reduce([
        padded[y:y + height, x:x + width] for y in range(5) for x in range(5)
    ])
    if changed[hole].any() or (changed & clear).any():
        raise RuntimeError("Shallow pattern escaped the depth-area boundary")

    neighbors = np.pad(background, 1, constant_values=True)
    near_edge = np.logical_or.reduce([
        neighbors[y:y + height, x:x + width] for y in range(3) for x in range(3)
    ])
    diagonal = np.s_[height // 8:height // 3, width // 8:7 * width // 8]
    if not (changed & near_edge & ~background)[diagonal].any():
        raise RuntimeError("Shallow pattern omitted partial tiles along the diagonal boundary")


def main():
    viewer, cache, work_dir = map(Path, sys.argv[1:])
    gdal.UseExceptions()
    enc = work_dir / "IRREGDEP.000"
    write_depth_area(enc)
    check_pattern(render(viewer, cache, enc, "off"), render(viewer, cache, enc, "on"))


if __name__ == "__main__":
    main()
