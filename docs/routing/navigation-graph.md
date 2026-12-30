# Portable connectivity

The generator triangulates a depth or dredged-area polygon with GEOS constrained
Delaunay triangulation. Holes remain outside the mesh. Every triangle supplies
three mutually connected edge midpoints. Two triangles with a shared edge
therefore have a common portal. Matching coordinates can connect across cells
and packs.

The graph is vessel independent. The feature fingerprint and geometry identify
the source. A triangle or portal by itself never proves coverage or adequate
clearance. [Route planning](pathfinding.md) reads the charts themselves and no
longer uses this graph.

## Limits

Preparation skips polygons above 2 MiB, invalid shapes and edges crossing the
longitude wrap.
