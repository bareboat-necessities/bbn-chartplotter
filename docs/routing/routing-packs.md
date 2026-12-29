# Routing packs

Route planning reads the vector features of the installed regions and needs no
index of its own. Install adjoining regions for routes near a pack boundary.

Pack v5 regions also carry a `routing.sqlite` with
[compact routing references](sqlite-storage.md). Earlier versions of the planner
read it, and they refuse a pack without it. The present version accepts both.

Regional relief has no role in routing. At close zoom the 3D viewer
looks up the chart's original soundings, contours and depth areas through
the chart's own spatial reference index. Missing or unreadable chart
references use the finest covering world relief in memory.
