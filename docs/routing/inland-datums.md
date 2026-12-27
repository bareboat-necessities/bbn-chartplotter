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

## Interpretation

Both datasets report product specification 10 and edition 2.4. The
[Inland ENC 2.4 catalogue, corrigendum 2](https://github.com/cesniti/iehg_gitbook/blob/edition-2.4/.gitbook/assets/ienc_fc_24_corr2.xml#L8026-L8056)
defines the following values of `verdat`.

* 31 is a local low water reference level.
* 34 is equivalent height of water (GlW), defined at a specified low
  discharge. Actual levels can fall below this reference.
* 35 is highest shipping height of water (HSW), a navigation limit.

[ES-RIS 2025/1](https://www.cesni.eu/wp-content/uploads/2024/11/ES-RIS25_signed_en.pdf),
page 301, sections 4.2–4.4 distinguishes the sounding and vertical datums
in DSPM. The depth bound in the Rhine cell is relative to GlW. Applying
the same adjustment to an HSW-referenced structure would require an
independent local transformation. No general offset follows from this
enumeration. Check object and regional overrides before using dataset
metadata.

## Scoped gauge adjustments

For an otherwise usable local datum pass a GaugeReference in
PassageConditions.soundingGauge or clearanceGauge. Obtain the exact
LocalDatumOrigin from the chart query, including generation and metadata
record. Supply gauge and authority identifiers, a certified connected disk
(up to 50 km), signed offset to the chart reference and positive uncertainty.
The transformation must be valid for the entire conditions interval.

Add the offset to the gauge reading. Subtract transformation uncertainty
from the minimum for depth and add it to the maximum for overhead clearance.
Gauge reading error must already be covered by the input extrema. A gauge
cannot substitute for the survey or operation evidence. Do not combine a
gauge correction with a TideReference. The synthetic local datum 24 case
tests these rules. Neither real Inland ENC probe has sufficient evidence
for such a transformation. In particular, GDAL's partial Inland ENC
dictionary still raises incompleteModel independently of the vertical datum.
