# Terrain heights and charted depths

The CDLOD heightfield renders signed metres with provenance and an explicit
datum status. Worldwide terrain and blends of regional crops with the
worldwide surface provide approximate visual elevations. The viewer issues
no datum requests while loading that surface.

The nautical chart draws its active ENC geometry independently. Coverage
polygons retain their holes and chart precedence. In 3D nautical mode, the
ordinary chart owns its covered pixels ahead of the visual terrain. Existing
soundings, contours, least depths, drying heights and hazard attributes come
from the chart's authoritative feature records.

## ENC observations

S-57 uses the DSPM SDAT value and geographically applicable M_SDAT for sounding
datum. The datum encoded by VERDAT on a height or clearance object does not
supply a sounding datum. Producers split depth contours, depth areas and
groups of soundings at sounding-datum changes. S-101 uses geographic Sounding
Datum features for attribute-based depths. Native S-101 Sounding Z uses its
explicit vertical CRS. [IHO S-57 UOC 4.4.0, §2.1.2–2.1.3](https://iho.int/uploads/user/pubs/standards/s-57/S-57%20Appendix%20B.1%20Annex%20A_Ed%204.4.0_FINAL.pdf) · [IHO S-101 2.1.0 Annex A](https://registry.iho.int/testbed/view.do?category=product_ID&domainS=ALL&idx=234&product_ID=S-101&statusS=ALL)

Normalized ENC observations retain their source record ordinal, datum and
geographic coverage. A prepared index intersects polygons and contours with
the regions that define the applicable sounding reference. It preserves
no-data holes and marks incompatible claims as unresolved. Chart feature
queries retain the encoded depth, source units and source attributes.

## Regional elevation sources

Regional elevation crops are cached in their native reference. The visual
normalizer builds regional tiles independently of chart portrayal and records
the approximate status of the result. Automatic tilt and exploration show this
surface beneath nautical overlays. The explicit 3D chart mode shows terrain
where exact active ENC coverage leaves gaps. The composer uses the best available compatible observation at each shared
lattice point. It carries source and sample attribution, datum compatibility
and approximate blending status into the normalized tile. It keeps a break
in material classification when sources disagree about the shoreline. Where
a source validity mask ends, lower-resolution or worldwide coverage fills
missing observations. The original raster datum and available uncertainty are
retained for provenance.

Applications that need a physical transformation between documented datums
can use the separate C++ `VerticalDatumService`. Its providers take the
position, source and destination datums, horizontal frame, epoch and
uncertainty limit. They return an upward shift with provenance and uncertainty,
or an unavailable result. Chartplotter's visual terrain does not use that
result as a sounding. [NOAA VDatum API](https://vdatum.noaa.gov/docs/services.html)
