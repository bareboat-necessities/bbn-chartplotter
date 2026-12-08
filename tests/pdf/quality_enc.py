#!/usr/bin/env python3
"""Create an S-57 portrayal cell for Chart No. 1 depth and seabed additions."""

import argparse
from pathlib import Path

from osgeo import gdal, ogr


def write_edge_accuracy(path, values):
    # GDAL writes edges and their topology, but its S-57 writer omits the
    # spatial ATTV field. Add QUAPOS to those existing ISO 8211 vector records.
    raw = path.read_bytes()
    output = bytearray()
    position = 0
    field_end = b"\x1e"
    while position < len(raw):
        leader = raw[position:position + 24]
        size = int(leader[:5])
        base = int(leader[12:17])
        length_width, offset_width, tag_width = map(int, (leader[20:21], leader[21:22], leader[23:24]))
        directory = raw[position + 24:position + base - 1]
        data = raw[position + base:position + size]
        entry_width = tag_width + length_width + offset_width
        quality = None
        if position:
            for index in range(0, len(directory), entry_width):
                entry = directory[index:index + entry_width]
                if entry[:tag_width] != b"VRID":
                    continue
                offset = int(entry[tag_width + length_width:])
                if data[offset] == 130:
                    record_id = int.from_bytes(data[offset + 1:offset + 5], "little")
                    quality = values.pop(record_id, None)
                break
        if quality is None:
            output += raw[position:position + size]
        else:
            field = (402).to_bytes(2, "little") + str(quality).encode("ascii") + b"\x1f" + field_end
            entry = b"ATTV" + f"{len(field):0{length_width}d}{len(data):0{offset_width}d}".encode("ascii")
            revised_size = size + len(entry) + len(field)
            revised_base = base + len(entry)
            output += (f"{revised_size:05d}".encode("ascii") + leader[5:12] +
                       f"{revised_base:05d}".encode("ascii") + leader[17:] +
                       directory + entry + field_end + data + field)
        position += size
    if values:
        raise RuntimeError(f"S-57 fixture omitted edges {sorted(values)}")
    path.write_bytes(output)


class SampleCell:
    def __init__(self, path):
        driver = ogr.GetDriverByName("S57")
        self.dataset = driver.CreateDataSource(str(path), options=["S57_CSCL=14000"])
        self.record = 0
        self.edge_accuracy = {}

    def add(self, acronym, fields, geometry=None):
        layer = self.dataset.GetLayerByName(acronym)
        feature = ogr.Feature(layer.GetLayerDefn())
        for key, value in fields.items():
            index = feature.GetFieldIndex(key)
            if isinstance(value, list):
                if value and isinstance(value[0], str):
                    feature.SetFieldStringList(index, value)
                else:
                    feature.SetFieldIntegerList(index, value)
            else:
                feature.SetField(index, value)
        if geometry is not None:
            feature.SetGeometry(geometry)
        layer.CreateFeature(feature)

    def primitive(self, acronym, record_name, geometry, **fields):
        self.record += 1
        self.add(acronym, {"RCID": self.record, "RVER": 1, "RUIN": 1,
                           "RCNM": record_name, **fields}, geometry)
        return self.record

    def node(self, x, y, isolated=False):
        geometry = ogr.Geometry(ogr.wkbPoint)
        geometry.AddPoint_2D(x, y)
        return self.primitive("IsolatedNode" if isolated else "ConnectedNode",
                              110 if isolated else 120, geometry)

    def edge(self, start, end, vertices, quality):
        interior = ogr.Geometry(ogr.wkbLineString)
        for vertex in vertices:
            interior.AddPoint_2D(*vertex)
        record = self.primitive(
            "Edge", 130, interior,
            NAME_RCNM_0=120, NAME_RCID_0=start, ORNT_0=255, USAG_0=255, TOPI_0=1, MASK_0=255,
            NAME_RCNM_1=120, NAME_RCID_1=end, ORNT_1=255, USAG_1=255, TOPI_1=2, MASK_1=255,
        )
        if quality != 1:
            self.edge_accuracy[record] = quality
        return record

    def feature(self, name, object_code, primitive, records, **attributes):
        self.record += 1
        component = 110 if primitive == 1 else 130
        fields = {"RCID": self.record, "PRIM": primitive, "GRUP": 1,
                  "OBJL": object_code, "RVER": 1, "AGEN": 540, "FIDN": self.record, "FIDS": 1,
                  "NAME_RCNM": [component] * len(records), "NAME_RCID": records,
                  "ORNT": [1] * len(records), "USAG": [1] * len(records),
                  "MASK": [2] * len(records)}
        self.add(name, {**fields, **attributes})

    def shape(self, name, code, points, qualities, area=False, **attributes):
        nodes = [self.node(*point) for point in points]
        if area:
            nodes.append(nodes[0])
            points = (*points, points[0])
        edges = []
        for i, quality in enumerate(qualities):
            x0, y0 = points[i]
            x1, y1 = points[i + 1]
            midpoint = ((x0 + x1) / 2, (y0 + y1) / 2)
            edges.append(self.edge(nodes[i], nodes[i + 1], [midpoint], quality))
        self.feature(name, code, 3 if area else 2, edges, **attributes)

    def area(self, name, code, left, bottom, right, top, qualities=(1, 1, 1, 1), **attributes):
        self.shape(name, code, [(left, bottom), (left, top), (right, top), (right, bottom)],
                   qualities, area=True, **attributes)

    def point(self, name, code, x, y, **attributes):
        self.feature(name, code, 1, [self.node(x, y, isolated=True)], **attributes)


def write_example(path):
    cell = SampleCell(path)
    cell.area("M_COVR", 302, -70.03, 42.0, -69.97, 42.041, CATCOV=1)
    cell.area("DEPARE", 42, -70.03, 42.0, -69.97, 42.041, DRVAL1=20, DRVAL2=50)
    cell.shape("DEPCNT", 43, [(-70.025, 42.034), (-70, 42.034), (-69.975, 42.034)],
               (4, 1), VALDCO=18)
    cell.shape("DEPCNT", 43, [(-70.025, 42.037), (-70, 42.037), (-69.975, 42.037)],
               (1, 4), VALDCO=24)
    cell.area("WRECKS", 159, -70.025, 42.019, -70.012, 42.029, (1, 4, 1, 1),
              WATLEV=3, VALSOU=32, CATWRK=2)
    cell.area("OBSTRN", 86, -70.007, 42.019, -69.993, 42.029, (1, 1, 4, 1),
              WATLEV=3, VALSOU=34)
    cell.area("OBSTRN", 86, -69.988, 42.019, -69.975, 42.029, (4, 1, 1, 1),
              WATLEV=3, CATOBS=7)
    cell.point("SBDARE", 121, -70.018, 42.011, NATSUR=["4", "1/9"], NATQUA=["1", "/"])
    cell.point("SBDARE", 121, -70.0, 42.011, NATSUR=["4", "1", "17"], NATQUA=["1", "", "4"])
    cell.point("SBDARE", 121, -69.982, 42.011, NATQUA=["10"])
    cell.point("CTNARE", 27, -70.018, 42.005, INFORM="Discoloured water")
    cell.point("OBSTRN", 86, -70.0, 42.005, INFORM="Active submarine volcano", WATLEV=3)
    cell.point("OBSTRN", 86, -69.982, 42.005, INFORM="Underwater turbine", WATLEV=3, VALSOU=27)
    cell.dataset = None
    write_edge_accuracy(path, cell.edge_accuracy)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-example", required=True, type=Path, metavar="CELL.000")
    gdal.UseExceptions()
    write_example(parser.parse_args().write_example)
