# Charted relief at datum boundaries

The relief worker reads depth observations and material coverage from the pinned
normalized dataset generation. An observation retains the source record ordinal
and its original datum. Its position and signed height in metres are derived
for interpolation. The original depth, source units and source attributes stay
in the feature database.

S-57 uses the DSPM SDAT value and geographically applicable M_SDAT for sounding
datum. The datum encoded by VERDAT on a height or clearance object does not
supply a sounding datum. The encoding guide requires producers to split
depth contours, depth areas and groups of soundings at a sounding-datum change.
S-101 uses geographic Sounding Datum features for attribute-based depths.
Native S-101 Sounding Z uses its explicit vertical CRS. A geographic area
cannot supply a missing native Sounding Z reference. [IHO S-57 UOC 4.4.0,
§2.1.2–2.1.3](https://iho.int/uploads/user/pubs/standards/s-57/S-57%20Appendix%20B.1%20Annex%20A_Ed%204.4.0_FINAL.pdf)
· [IHO S-101 2.1.0 Annex A, geographic Sounding Datum and Sounding Z](https://registry.iho.int/testbed/view.do?category=product_ID&domainS=ALL&idx=234&product_ID=S-101&statusS=ALL)

A bounded, prepared topology index returns region candidates for a geometry.
GEOS overlay intersects the geometry with those regions before contour sampling
or depth-area interpolation. Regions and features are evaluated in a continuous
local longitude copy. Polygon holes and multipart features are preserved.
Area-only or line-only intersections are emitted in the dimension of the
source observation. A chart point or a contour running along a shared metadata
edge records all applicable regions. Incompatible claims leave that
observation unresolved.

Each contour portion contributes interior samples, including portions shorter
than one sampling interval. This avoids copying an encoded depth twice at a
cut point. The sampler interpolates coordinates in the geographic reference
before projection, so a projected chord cannot leave a narrow datum area.
Unit conversion and sign apply after metadata resolution. Drying heights
therefore remain positive physical elevations relative to their own sounding
reference.

The normalized relief cache keeps datum-region polygons clipped to effective
charted water and no-data holes. Known datum portions can each produce a
separate, masked depth raster with its own physical reference. The bounded
interpolator uses observations for that datum only. Ambiguous and unknown
observations retain their record identity and datum status. The raster cache
provides no zero offset or substituted surface for those portions. A portion
below the raster resolution can still contribute original point constraints or
contour samples. The mesh stage uses the existing vertical-datum model to
qualify physical surfaces before fusion. Each normalized raster retains its
exact depth-area footprint with land, unsurveyed areas, and coverage exclusions
removed. Warped samples are checked against that footprint before they enter
the physical surface or its datum provenance.

Prepared normalized relief partitions use `relief-enc-v12`. Older relief
partitions are rebuilt on demand. The source and portrayal cache versions are
independent. Builds with the feature database disabled use the existing direct
S-57 relief path.

The fast offline tests exercise narrow regions, coincident edges, holes,
overlapping claims, the antimeridian, mixed S-57 Sounding Z, explicit native
S-101 Sounding Z, split depth areas and reopening prepared partitions with the
source database unavailable. Run the existing normalized terrain measurements
with `normalized-relief-tests --benchmark`.

On one Debian Trixie amd64 run of the synthetic mixed-datum fixtures, cold
preparation took 12.4 ms for S-57 and 16.6 ms for S-101. Cached reopening and
inspection took 0.06 ms and 0.04 ms, respectively. The peak managed CPU
allocation for either fixture was 7.8 MiB. Process peak RSS for the benchmark
run was 74.8 MiB, including GDAL and the other fixtures. These measurements
describe the small offline fixtures.
