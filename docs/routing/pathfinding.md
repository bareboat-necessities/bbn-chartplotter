# Search behavior

A request for one balanced or shortest passage is planned on
[charted water maps](#charted-water-maps). Requests for alternatives, for
another mode or with a geographic forecast provider use the
[graph search](#graph-search). So do regions the maps do not support, and
searches that end without a clear answer on them.

## Charted water maps

The planner draws depth areas, survey quality, land, structures and rules on
grids in degrees. In each cell the
[largest scale](../routing.md#best-scale-and-activity-restrictions) decides, and
the vessel decides whether the cell is open. Three maps cover the same region:

| Map | Cell size | Purpose |
| --- | --- | --- |
| Wide | Four coarse cells | Finds the way around whole islands |
| Coarse | 25–75 m depending on the distance | Follows that way closely |
| Fine | A quarter of half the corridor width, at least 3 m | Decides at narrow parts |

The region extends beyond the points by half the distance plus 30 km. It is
drawn in blocks when the search first reaches them, so open water that nobody
crosses costs nothing. Every cell knows its distance to the nearest danger, up
to 16 cells away.

1. If the maps show open water all along the straight legs, only these are
   checked against the charts.
2. A front spreads over the wide map from both ends and over the coarse map
   along what it found. It measures the distance in any direction rather than
   in eight, which keeps the way over open water straight.
3. The fine map confirms narrow parts. Cells without a way through are closed
   and the search repeats.
4. The way is pulled tight. Waypoints stay only where a leg cannot pass, and
   each moves to the place where its legs cost least.
5. The [full check](route-validation.md) tests the result against the original
   chart features. Whatever it rejects is closed on the maps for the next
   proposal, up to twelve times.

A cell with an edge through it may still hold a passage. If there is no way
over open cells the search tries these too, and settles them on the fine map.
When this fails as well, the charted water ends before the destination and the
result says so. The maps only suggest where to go. No route is returned without
the full check.

Balanced mode counts each waypoint as `turnPenaltyMeters`, but at least 0.1% of
the distance within 40–150 m. A metre close to a danger costs up to 60% more and
one in an area with rules 20% more. Shortest-distance mode drops both and passes
dangers as closely as the vessel may. `channelWeight` has no effect here. Use
`preferredChannels` to follow fairways.

`edgeBudget` limits each search to 16 cells per unit. In the report `regions`
counts proposals, `searchExpansions` cells and `visibilityTests` the legs that
were tested on the maps. Regions across the 180° meridian or close to a pole have
no maps.

## Graph search

Short routes use visibility A* over a metric water mask. Windows with more
than `visibilityVertexBudget` vertices switch to the sparse triangle graph, or
to a [grid](#long-detours) where the shores are very detailed.
The default is 2,048. Set 2 to exercise the mesh on small fixtures.
The reference Dijkstra search uses zero heuristic. Euclidean distance
is a lower bound on the nonnegative edge costs within a single projection.

## Long detours

The water between two distant places can lead far away from the line between
them. The graph search has two ways to find it.

### Regional grid

For single-result balanced and shortest-distance trips of 18 NM or more,
the planner can try a regional grid when there are no via points
or geographic forecast provider. Requests with an `environment` provider
use a separate itinerary search with multiple proposals. On static trips
it checks the mandatory endpoints before spending time on a long direct
track. There is no 100 NM cutoff. On overlapping NOAA scales a course
through the detailed coverage can be tried before the regional grid.
For the grid, one indexed scan per store reads depth areas, land,
spans and selected hazards into a
temporary grid of at most 2,500 × 2,500 cells. The window extends beyond
both endpoints so the path can double back around a peninsula. It uses a
local longitude/latitude scale, excluding polar and date-line windows.
Cell size starts at 40 m. The grid may miss narrow channels or obstacles.

In balanced or preferred-channel mode, when a direct leg fails, a single
proposal can follow connected NOAA recommended tracks (`RECTRC`). The
planner looks for a track within 30 m of both requested endpoints, joins
at shared chart vertices and checks the resulting passage with the original
boat and endpoints. Directional tracks are excluded from this proposal.
If the lines break, the usual water search can still try a detour. It may
leave the ICW. Review the actual path and use via points for required stops.
When no path passes, a track gap is reported separately from chart hazards
on the direct line. No unverified connections are exported.

Eight-way search starts at the more confined end to limit work in open
water. Balanced mode puts an extra cost on passages only a pixel from the
edge. Straight chords reduce the number of turns. The full validator checks
the resulting track in the requested direction against the original chart
features, including the vessel sweep, coverage and crossing clearances.
The planner can mask conflicting features and retry once within the same
edge budget. Only a validated track can become a route candidate.

If endpoint checks fail solely on certain operational conditions or
generalized NOAA overview features, a failed result may also contain an
**unchecked sketch**. The orange sketch uses detailed chart geometry
and may omit generalized land, depth areas and bridge symbols without
heights from NOAA charts at 1:350,000 or smaller scale. In the search
grid a measured fixed span can clear an overlapping unknown bridge symbol
from a less detailed chart. Known low spans remain obstacles. The sketch
has no survey of the intervening legs. The UI labels it as unsuitable
for navigation. It keeps the editable draft visible in red and the sketch
outside the editor and guidance. The CLI reports
`unverifiedSketchLonLat` separately, returns exit code 3 and writes no GPX.
Detailed endpoint shoals, entry prohibitions and missing coverage still
stop the search.

### Rough course

`roughCourse` handles legs over ten nautical miles for which the regional grid
gives no validated candidate, and shorter ones without a way through a window
of 1 km. It draws the charted water on a coarse grid of at most six million
cells. In each cell the [largest scale](../routing.md#best-scale-and-activity-restrictions)
decides. A cell is open if its depth area, survey quality and structures suit
the vessel. An A* search over the grid prefers the middle of a channel and
returns a simplified course. The region extends beyond both ends by 35% of the
distance plus 20 km, and by the whole distance plus 60 km if that has no way
through.

For sketches of at least 131,072 cells, group the cells into 8 × 8 blocks.
A single open cell makes a block open. A reverse flood from all candidate
arrival blocks rules out disconnected departures. It also bounds the number
of fine moves left. If the nearest arrival is `d` block moves away, at least
`8 × (d − 1) + 1` fine moves are needed for `d > 0`. Sampling any fine path
every eight moves can only stay in the same block or reach a neighbour,
including diagonals. The flood never confines the search to one guessed
corridor.

A* uses the larger of that bound in metres and octile distance, which prices
the shared east and north displacement as diagonal steps. The narrowest
longitude spacing across the rows keeps the estimate conservative. Dijkstra
uses zero for both estimates. The planner can remove bends over open water
if all cells along a shortcut have the maximum sketch clearance. It looks
ahead up to 32 simplified points and leaves bank-side bends in place.

The course only says where to search. If the grid shows no way through, or the
search along the course fails, wider windows are skipped. A channel narrower
than a cell, 40 m or more depending on the region, can be missed. Regions
across the 180° meridian or beyond 80° latitude are not drawn. They use windows
around the direct line, up to 90 km wide.

The search follows the course in sections of about ten nautical miles. A
window with more than 2,048 vertices along its shores uses a grid of cells that
lie entirely in the water mask. The path over the grid is then shortened with
exact line-of-sight tests against that mask. In addition to the
nominal centre and side positions the frontier probes midpoints of connected
water intervals on the transverse cut. `portalBudget` limits the frontier
to 3–32 positions (default 12). Only the cheapest prefix per portal survives.
No global optimality is claimed.

A window can hold several surveys, and then the quality or the reference of
a large depth area is not the same everywhere. For a proposal its charted depth
is enough. Validation resolves both along the corridor. Soundings are resolved
at once, since each lies in one survey.

Balanced search charges five equivalent metres per edge and an extra 15%
of the distance outside charted fairways where available. Adjust
`turnPenaltyMeters` and `channelWeight` on the request. The penalty is a proxy
for turning effort. A verified direct track can still terminate search early.
Alternatives pay for repeated directed edges. Reject tracks when both have
less than 5% of their length outside a buffer of the other, using half the
beam or one metre, whichever is larger. These are preferences only.

The SDK accepts an `edgeBudget` of 1 to 10 million tests per planning
window, default 500,000. The CLI JSON report includes search expansions
and the number of triangle records loaded across windows. Repeated windows
can load a record more than once.

`avoidLocks`, `avoidOpeningBridges` and `minimumWaitingTime` search for
bypasses of the respective scheduled passages. Among independently validated
proposals these modes prefer fewer lock transits, fewer bridge openings or
less confirmed transit allowance respectively. The last measure includes
operating time and is a proxy for waiting. This heuristic can miss a better
passage that still involves a lock or an opening. The vessel permissions on
locks and bridges are hard constraints in every mode.

## CPU use and cancellation

A calculation uses up to `max(1, available CPUs − 1)` routing threads,
including the engine worker. The default respects process affinity where
available. Other engine tasks have their own scheduling. This limit leaves
room for other work on multicore systems without pinning a particular CPU.

Grid clearance uses independent strips with an overlap as wide as the
maximum clearance in cells. Only the centre rows of each strip are copied
out. Large corridor queries can resolve metadata for separate datasets in
parallel with private GEOS contexts. The SQLite candidate scan stays
ordered, as do queries sharing a resource budget. Helpers join before
the next phase. Short jobs can stay on the engine worker alone.

Search queues, grid strips, chart scans and metadata and validation loops
periodically yield to the operating system and check for cancellation.
Scheduling is cooperative. Individual database and geometry calls may
take longer than one batch. See the [routing measurements](benchmarks.md)
for the test cases and limits of the comparison.

## Balanced passage comparison

When a verified direct passage has less than one quarter of the draft in
reserve above the specified minimum UKC, a single-result balanced request
also tries a shortest-distance search with that much extra reserve. Recheck
the proposal at the original constraints. The extra reserve is only a
search preference. The original candidate remains available if there is no
better solution. Set `clearanceWeight` to zero to skip the additional search.

Compare verified alternatives by length in metres, multiplied by
1 + clearanceWeight × clamp(1 − 2 × reserve / draft, 0, 1). Add
durationWeight × elapsed seconds × cruising speed in m/s when known.
Add turnPenaltyMeters × (1 + heading change in degrees / 90) for each
corner. The default weights are 0.20 for clearance and 0.25 for duration.
Channel preference influences proposal generation. These scores are
heuristics and do not certify a globally optimal route.

For diagnostic runs use `--routing-algorithm dijkstra`,
`--routing-visibility-vertices 2`, `--routing-portal-budget 12` or
`--routing-edge-budget 500000`.
