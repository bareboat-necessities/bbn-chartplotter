# Search behavior

One search serves every request. It plans on [maps of the charted
water](#charted-water-maps) drawn for the vessel, and an [independent
check](route-validation.md) against the original chart features decides. The
maps only suggest where to go. No route is returned without that check.

## Charted water maps

The planner draws depth areas, survey quality, land, structures, dangers and
rules on grids in degrees. In each cell the
[largest scale](../routing.md#best-scale-and-activity-restrictions) decides, and
the vessel decides whether the cell is open. Three maps cover the same region:

| Map | Cell size | Purpose |
| --- | --- | --- |
| Wide | Four coarse cells | Estimates the distance that is left |
| Coarse | 25–75 m depending on the distance | Finds the way |
| Fine | An eighth to a quarter of half the corridor width, at least 3 m | Decides at narrow parts |

The region extends beyond the points by half the distance plus 30 km. It is
drawn in blocks when the search first reaches them, so open water that nobody
crosses costs nothing. Every cell knows its distance to the nearest danger, up
to 16 cells away. Longitudes continue across the 180° meridian. Beyond 86° there
are no maps and only the direct legs are checked.

## Finding a passage

1. If the maps show open water all along the straight legs, only these are
   checked against the charts.
2. A front spreads over the coarse map from the departure. It measures the
   distance in any direction rather than in eight, which keeps the way over open
   water straight. A second front from the destination over the wide map tells it
   about how far the rest is.
3. A strait can be narrower than a coarse cell. The front also enters cells that
   are only partly open. Where it comes out of them, the fine map has to show a way
   from one side to the other before the front goes on. Otherwise the step
   between the two waters is closed and the front continues from elsewhere.
4. The way is pulled tight. Waypoints stay only where a leg cannot pass, and
   each moves to the place where its legs cost least.
5. The full check tests the result. Whatever it rejects is closed on the maps for
   the next proposal, up to twelve times.

The search therefore compares a narrow passage with the way around it from the
beginning, such as the East River with the way around Long Island. With via
points each leg is searched on its own. The search does not move a required
position.

In balanced and preferred-channel mode a trip without via points can follow
connected NOAA recommended tracks (`RECTRC`) when the direct leg fails. The
planner looks for a track within 30 m of both ends, joins at shared chart
vertices and checks the whole passage. Directional tracks are excluded. If the
lines break, the search on the maps continues and may leave the ICW. When no path
passes, the gap in the track is reported apart from the hazards on the direct
line.

`edgeBudget` limits each search to 16 cells per unit. A look at a narrow part on
the fine map is a search of its own. In the report `regions`
counts proposals, `searchExpansions` cells and `visibilityTests` the legs that
were tested on the maps. `--routing-algorithm dijkstra` searches without an
estimate of the distance ahead. It takes longer and finds the same way.

## Modes

Prices are per metre, in addition to the distance itself.

| Mode | What the search prefers |
| --- | --- |
| `balanced` | Few waypoints and some distance from dangers. A waypoint costs `turnPenaltyMeters`, but at least 0.1% of the distance within 40–150 m. A metre close to a danger costs up to 60% more and one in an area with rules 20% more |
| `shortestDistance` | Only the distance. Passes dangers as closely as the vessel may |
| `fastestPassage` | Only the time, with a constant current. Requires cruising speed |
| `fewestTurns` | As balanced, with four times the price of a waypoint |
| `preferredChannels` | As balanced, and a metre outside charted fairways costs double |
| `greatestClearance` | A metre at a distance of `d` metres from a danger costs 1 / (1 + d / 10) more |
| `avoidLocks`, `avoidOpeningBridges`, `minimumWaitingTime` | As balanced, then closes the scheduled passages on the route one after the other and keeps what gets by with less |

When a verified direct passage has less than one quarter of the draft in
reserve above the specified minimum UKC, a balanced request also tries a
shortest-distance search with that much extra reserve. The proposal is checked
again at the original constraints. The original candidate remains if there is no
better one. Set `clearanceWeight` to zero to skip the additional search. A direct
leg under a side span is compared with one through a higher opening of the same
bridge in the same way.

## Alternatives

Alternatives pass other sides of islands and shoals. For each place where
something stands beside the route, the planner draws a line from shore to shore
and estimates on the maps what a way around it costs. It then closes these lines
one at a time, cheapest first, and searches again. A route of more than three
times the length of the first one is left out, and so is one that follows the
same water. A river without another branch has no alternatives.

Balanced results are ordered by length in metres, multiplied by
1 + clearanceWeight × clamp(1 − 2 × reserve / draft, 0, 1). Add
durationWeight × elapsed seconds × cruising speed in m/s when known.
Add turnPenaltyMeters × (1 + heading change in degrees / 90) for each
corner. The default weights are 0.20 for clearance and 0.25 for duration.
These scores do not certify a globally optimal route.

## When there is no passage

The result names what is in the way of the direct line, or why the vessel cannot
be at a required position. It offers the nearest usable water in `nearbyWater`.

If the ends of a trip of 18 NM or more fail only on operational conditions or
generalized NOAA overview features, the result may also contain an **unchecked
sketch**. It ignores areas with rules that somebody has to look into, and lets a
sufficient charted height of a bridge replace a symbol without one from a less
detailed chart. Land, shoals and low spans stay closed. The orange sketch has no
survey of the legs between its ends, and the UI labels it as unsuitable for
navigation. It keeps the editable draft visible in red and the sketch outside
the editor and guidance. The CLI reports `unverifiedSketchLonLat` separately,
returns exit code 3 and writes no GPX.

## CPU use and cancellation

A calculation uses up to `max(1, available CPUs − 1)` routing threads,
including the engine worker. The default respects process affinity where
available. Other engine tasks have their own scheduling. This limit leaves
room for other work on multicore systems without pinning a particular CPU.

Several threads read the charts for the maps and resolve metadata for separate
datasets with private GEOS contexts. The search itself uses one. Helpers join
before the next phase. Short jobs can stay on the engine worker alone.

Search queues, chart scans and metadata and validation loops
periodically yield to the operating system and check for cancellation.
Scheduling is cooperative. Individual database and geometry calls may
take longer than one batch. See the [routing measurements](benchmarks.md)
for the test cases and limits of the comparison.
