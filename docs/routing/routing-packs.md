# Routing packs

Pack v5 requires a compact routing database in every vector region.
The generator runs offline preparation and verification before packaging.
Installed charts provide both the original geometry and its
[compact routing references](sqlite-storage.md). Matching uses the source
fingerprint and original geometry hash. A mesh cannot replace a missing
feature shard. Install adjoining regions for routes near a pack boundary.

Regional relief has no role in routing. At close zoom the 3D viewer
looks up the chart's original soundings, contours and depth areas through
the chart's own spatial reference index. Missing or unreadable chart
references use the finest covering world relief in memory.
