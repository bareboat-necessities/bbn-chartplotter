# Portable connectivity

The generator triangulates a depth or dredged-area polygon with GEOS constrained
Delaunay triangulation. Holes remain outside the mesh. Every triangle supplies
three mutually connected edge midpoints. Two triangles with a shared edge
therefore have a common portal. Matching coordinates can connect across cells
and packs. For unequal edge subdivisions, sparse search also tries links
between consecutive portals and boundary samples sorted along four axes.
This does not guarantee complete connectivity. Coordinate rounding is for search only.

The graph is vessel independent. The feature fingerprint and geometry identify
the source. Resolve depth bounds and survey accuracy from the feature store at
query time. Construct a metric water mask by clipping qualifying depth to cell
coverage, removing exclusions and buffered barriers, and eroding for the vessel.
Only edges contained by the prepared mask participate in sparse search.
The resulting proposal must pass independent checks on original chart records.
A triangle or portal by itself never proves coverage or adequate clearance.

## Limits

Preparation skips polygons above 2 MiB, invalid shapes and edges crossing the
longitude wrap. Legacy visibility search still supports wrapped routes.
Sparse loading is bounded to 100,000 triangles and approximately 62,000
nodes per planning window. Only the 64 nearest connector candidates at each
endpoint are tested. These approximations can miss passages. An unsuccessful
bounded search is inconclusive.
