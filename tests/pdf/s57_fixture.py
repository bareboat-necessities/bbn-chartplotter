from osgeo import ogr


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
