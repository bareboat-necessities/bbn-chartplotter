# Inland vertical references

The [ELWIS feed](https://www.elwis.de/DE/dynamisch/IENC/enc-dateien/ienc_feed.xml)
and [USACE catalogue](https://ienccloud.us/ienc/products/catalog/IENCU37ProductsCatalog.xml)
provided the following cells. Inspection used GDAL 3.10.3 with updates applied.

| Cell | Edition / update | DSPM_SDAT | DSPM_VDAT | DUNI |
| --- | --- | --- | --- | --- |
| 1W7RH580 | 11 / 0 | 34 | 35 | 1 |
| U37UM155 | 102 / 1 | 31 | 31 | 1 |

The Rhine cell encodes separate sounding and elevation references. The
Mississippi cell's primary navigation span note specifies 30 m at centre
span **minus the St. Louis gauge**. It also calls for consulting the bridge
profile. Numeric equality of dataset references does not establish usable
overhead clearance, a width at the vessel's height or a current gauge level.

Keep local observations tied to the dataset generation and metadata origin.
Neither file alone establishes a time-valid gauge transformation. The
validator continues to reject uncertain local depths. No static chart or
gauge conversion was inferred from the codes. These observations describe
the inputs, not successful passage tests.
