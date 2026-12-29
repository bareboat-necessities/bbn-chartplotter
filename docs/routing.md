# Offline passage planning

For the viewer, start with [planning a route](user-guide.md#plan-a-route) or the [route editor screenshots](routing/route-editor/implementation.md). For the engine, see the [architecture](routing/architecture.md), [depth evidence](routing/depth-evidence.md), [real chart tests](routing/regional-validation.md) and [limitations](routing/limitations.md).

See [navigation connectivity](routing/navigation-graph.md), [SQLite storage](routing/sqlite-storage.md), [packs](routing/routing-packs.md), [pathfinding](routing/pathfinding.md) and [measurements](routing/benchmarks.md).


Build with the SQLite feature database enabled. Start an engine with the local cache directory or an explicit feature database. A validation task needs no surface, display or event loop.

```cpp
chart_api::chart::RoutingProfile vessel{.lengthMeters = 10, .beamMeters = 3, .draftMeters = 2,
    .airDraftMeters = 14, .minimumUnderKeelClearanceMeters = 0.5};
auto task = engine->routing().validate({{0, -0.01}, {0, 0.01}}, vessel);
auto result = task.waitForResult();
if (result && result.value()->hasValidatedRoute()) {
    auto xml = chart_api::chart::writeRouteGpx(result.value()->preferred());
}
```

SDK coordinates above are latitude then longitude in degrees. These synthetic coordinates have no navigational significance. Supply all four positive dimensions. Allowances default to zero. Set them for the vessel, survey and operating conditions. Call `cancel()` on the task to request cancellation. Inspect the operation handle for scheduling errors. Wait on the host thread, outside engine worker callbacks. In a long-running host subscribe to OperationCompleted, OperationFailed and OperationCancelled and dispatch with `processEvents()` until the batch has received its terminal events. Waiting for a result can return before event publication. If the queue fills, wait for notification, dispatch and retry scheduling.

```sh
chartplotter --validate-route test.gpx --cache-dir ./cache \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --minimum-ukc 0.5 --minimum-lateral-clearance 3 --route-report report.json
```

The routing command must come first. Supply one GPX route with 2–2048 points. Output uses longitude then latitude. Exit 0 indicates a candidate. Exit 3 means no candidate was verified and includes validation errors and exhausted searches. Inspect the report status and issues to distinguish them. Other nonzero codes indicate command or I/O errors. This CLI example assumes zero squat, motion, turning radius and position, depth and height allowances. With explicit vessel dimensions you can set these in metres with `--squat-allowance`, `--motion-allowance`, `--minimum-turning-radius`, `--position-uncertainty`, `--chart-position-uncertainty`, `--depth-uncertainty` and `--height-uncertainty`. A saved `--vessel-profile` already supplies them. Resolved chart accuracy still applies.

## Interpretation

The validator uses the mounted chart packs and local feature store, including shards. It checks the geodesic corridor against the original indexed vector features. It intersects depth areas with their own cell coverage after removing exclusions. It retains adverse observations across overlaps, except for the outlines of smaller-scale NOAA charts where a [larger scale decides](#best-scale-and-activity-restrictions). For the same producer and cell, a higher numeric edition or a later numeric update in that edition takes precedence for positive coverage. A superseded depth area cannot fill a gap in the replacement. Unknown edition order provides no basis for discarding a hazard. Modeled data, CM93 and individual soundings cannot establish continuous depth. The minimum reported UKC subtracts draft, squat and motion from the lowest applicable depth, including limiting soundings, contours and confirmed sill depths. Only qualifying depth areas can establish continuous depth. Required clearance and depth uncertainty are additional acceptance thresholds. For each observation the validator takes the maximum of the configured vertical allowance and the resolved chart accuracy, including applicable survey areas. It rejects ambiguous accuracy and horizontal uncertainty outside the configured corridor allowance. A local datum (code 24) is scoped to its source generation and metadata origin. Equal codes from unrelated local references cannot establish continuous clearance.

The [swept footprint](routing/geometry.md) uses beam and lateral allowances on straight legs and bounded rotating hulls at tangent turns. See [bridge evidence](routing/bridge-clearance.md) and [inland references](routing/inland-datums.md). A prohibited area, a bridge without a verified span or an unconfirmed gate blocks acceptance. Other charted rules come with the route as advisories. Static validation excludes water levels, currents and operational windows. Only charted conditions and supported feature classes are checked. Survey metadata and regional restrictions may be incomplete. Revalidate after updates and before use. A candidate is for planning only and cannot guarantee safe passage.

## Generate a passage

```sh
chartplotter --route-from -0.01,0 --route-to 0.01,0 --cache-dir ./cache \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --minimum-ukc 0.5 --route-alternatives 2 --route-report route.json --route-export route.gpx
```

CLI coordinates are longitude,latitude. Repeat `--route-via` in travel order. GPX exports the preferred passage. The SDK offers `calculate(start,destination,vessel)`, `calculate(start,destination)`, `calculateTo(destination)` and `calculateVia(start,via,destination)`. The last three require [confirmed vessel settings](routing/vessel-profiles.md). See [passage validity and recalculation](routing/route-validation.md). A current valid fix is required for calculateTo.

The planner looks for a short way with few turns on [maps of the charted water](routing/pathfinding.md#charted-water-maps) that it draws for the vessel. A clear direct itinerary needs no search. Each proposed route goes through independent validation against the original chart evidence, and anything that rejects it is avoided by the next proposal.

Requests for alternatives or for another mode use a [graph search](routing/pathfinding.md#graph-search). For a leg over 10 NM it [sketches a rough course](routing/pathfinding.md#long-detours) on the charts and searches in detail along it. Shorter legs start with windows of 250 m and 1 km around the direct line and use the sketch if these have no way through. A wreck, obstruction or isolated rock can also trigger a 50 m search if the vessel corridor fits.

A start or destination in a marina is often in water without a sufficient charted depth. The search does not move it. The result then names the reason and offers the nearest usable water in `nearbyWater`.

The graph search uses a visibility graph for smaller problems and a triangle graph when the visibility budget is exceeded. Balanced mode accounts for turn costs. Shortest-distance mode prioritizes length. A request accepts up to 32 via points and one to five candidates.

| Search setting | Default | Allowed range |
| --- | ---: | ---: |
| `--routing-visibility-vertices` | 2,048 | 2–2,048 |
| `--routing-portal-budget` | 12 | 3–32 |
| `--routing-edge-budget` | 500,000 | 1–10,000,000 |

For a single passage the graph search divides a long course into up to 64 sections of about 10 NM each, with windows of 1 and 3 km around the course. Only the cheapest path to each intermediate crossing survives. With via points each leg is searched on its own. A bounded search can miss feasible routes. Exhausting a budget does not prove that the destination is unreachable.

## Storage, viewer and guidance

Add `--save-vessel-profile default` to a route command with explicit vessel settings to save a viewer profile. Subsequent CLI requests can use `--vessel-profile default` in place of dimensions and margins. Saving under an existing name replaces the item. Profiles and route points live in navigation.sqlite under the user data directory, separate from the disposable chart cache. SDK hosts can override `options.storage.navigationDatabase`. The SDK returns saved points for fresh validation, never a stored clearance decision.

In the viewer, Ctrl+click marks departure, then destination. Use Ctrl+Shift+click for intermediate points. Ctrl+Alt+Enter uses the chart centre and Shift adds a via point. Ctrl+Alt+Tab cycles alternatives. Ctrl+Alt+S saves the selected plan as `viewer`. Ctrl+Alt+L loads and validates it with the selected profile. Ctrl+Alt+Esc cancels or clears the plan. No plan is automatically activated. Checking a route requires indexed vector features and a complete vessel profile. The editor can save unfinished drafts. Open **Routes** in the menu or press Ctrl+Alt+Q. A tap on the chart places a point on release. Drag the chart to pan and use **Add at center** for precision. After **✓**, select a point or leg for editing. If the editor is closed, the first of these shortcuts starts a new route and moves the previous one to the library. **M** opens the ruler. **Make route** copies its points in order. The original measurement remains independent.

Use **More → Save** for a named draft, including unfinished routes. **Saved** opens the library, before the first point of a route or from **More** once the drawing is finished. It is available as soon as something was saved. Save a point as an independent mark and reuse it from **More → Marks**. Loading a draft or importing GPX requires a fresh check. **Check** tests the current path. **Auto route** requests a passage through the required stops. Review the proposal before choosing **Use route**. Moving a generated turn makes it a required stop. Accepting, saving and starting guidance are separate actions. See the [native viewer captures and replay instructions](routing/route-editor/implementation.md).

When a draft is open in two viewers, saving from one makes the other copy stale. A stale copy remains editable. Save it under another name or reopen the latest revision. Hosts should keep the revision returned by `draft()` or `saveDraft()` and pass it back on the next save, rename, duplicate or delete.

**More → GPX** imports route geometry, names, symbols and standalone marks. If a mark name is already in use, its imported namesake gets a suffix. The mark library is updated in one transaction. Export uses a new file and keeps any existing destination intact. The file limit is 8 MiB and the route limit is 2,048 points. Standalone marks do not count toward the route limit.

After **Use route** or a successful **Check**, export the unchanged passage to keep its chart cautions in the GPX route description. The CLI also writes these notes on `--route-export`. Leg numbers start at one and identify the first encounter. A rule may extend farther. Check **Cautions** or the JSON report if a receiver hides or shortens descriptions. Reopen the file with **Check** or `--validate-route` to test the imported coordinates against the selected boat and current charts. A description never authorizes passage.

Call `routing().guidance(candidate, activeLeg)` with a zero-based leg index to read guidance from a fresh fix. Cross-track (positive to starboard) and along-track distances share the WGS84 projection used by the monitor and tracker. Time to the waypoint requires positive closing speed. For continuous updates, call `routing().startGuidance(candidate.id, activeLeg)` on a current validated result. Read `navigation().snapshot().route` after host fixes or freshness changes. Use `suspendGuidance()`, `resumeGuidance()`, `confirmNextLeg(snapshot.revision, snapshot.leg)` and `stopGuidance()` on the routing facade. Confirm the revision and leg the operator reviewed. A lost fix blocks confirmation and restarts any required wait. A reliable fix inside the waypoint radius can restore a previously observed arrival. If a transition reports `historyLost`, refresh the navigation snapshot before acting. Multi-leg plans with positive turn radius cannot use the straight-leg tracker.

Graph searches reuse triangle connectivity and simplified geographic outlines in the cache's routing.sqlite. Charted water maps read the original outlines and need neither. Geometry is keyed by source fingerprint, WKB hash and generator table version, independent of vessel. Read failure falls back to source geometry. To warm this cache for a small region, use `chartplotter --prepare-routing west,south,east,north --cache-dir ./cache` with decimal degrees. Regional preparation streams spatial candidates from local and mounted stores in batches. A bounding box may cache extra outlines. Successful preparation establishes no survey, coverage or clearance claim. A full scan retires obsolete source fingerprints. Search still requires the original feature databases.

## Time and water levels

Use a [geographic forecast callback](routing/environmental-routing.md) for
different conditions by leg and [departure sampling](routing/passage-windows.md)
to test later starts. See [local gauge transformations](routing/inland-datums.md)
for chart-specific adjustments. The following example uses one interval.

Set `RoutingRequest::departure` to UTC and `vessel.cruisingSpeedKnots` to through-water speed. Candidates expose elapsed time and leg arrivals. To enable water levels or currents, set `accountForTides` or `accountForCurrents` and provide `PassageConditions`. The caller must establish that the bounds apply throughout the search region for the entire UTC interval. Include prediction uncertainty in those bounds. The minimum water level adds to depth. The maximum level at a crossing subtracts from available overhead clearance. Each reference must independently match the corresponding chart reference. A constant east/north current vector in m/s affects forward speed after correcting for cross current.

The implementation rejects expired or incompatible data. Timing assumes constant vessel speed and uses initial course on each leg. The CLI GPX reader uses only route geometry. To revalidate that geometry under new conditions use `validatePassage(points, request)` or pass the same departure, speed and environmental arguments to `--validate-route`. The supplied points must include every mandatory stop in order. Prepare any downloads first.

### Offline predictions and river stages

For an offline tide prediction set `conditions.station` to a `TideReference` instead of supplying water bounds. Identify an applicable station by provider (NOAA or XTide), ID and coordinates from the station catalogue. Supply a confirmed geographic radius up to 50 km, positive uncertainty covering prediction, interpolation and spatial variation, and the signed offsets from MLLW to the two named chart references. Each transformed water level is the station value plus its offset. Omit the clearance offset if unavailable. The planner checks the corridor against the confirmed radius, requires a matching continuous local series with no gaps over ten minutes and includes bracketing samples in its extrema. It subtracts uncertainty for depths and adds it for overhead structures. A nearby station alone cannot establish applicability. Unresolved local datums and unconfirmed transformations block use. River gauges can supply interval bounds directly in the applicable chart references.

### Opening spans and locks

The default profile excludes opening spans and locks. To plan a confirmed operation enable `allowOpeningBridges` or `allowLocks`, set `accountForTides`, and supply `PassageConditions::confirmedOpen` with an exact FeatureId from the chart, including its revision. Confirm usable dimensions and operating status for the whole interval, with an allowance for arrival uncertainty. An individual straight opening span needs charted open height and width, usable span geometry and a matching crossing water level. A lock confirmation requires chamber length, usable width, minimum available sill depth throughout the cycle, confirmed gates and a positive transit allowance. The allowance is charged on each intersecting leg. Charted barriers, separate gates, unresolved restrictions, operational notes and missing depth coverage still block acceptance. Inspect `candidate.locks` and `crossings[].openingRequired`.

Use separate intervals in `findDepartureWindows` for different scheduled openings. The search can defer departure to the next eligible interval. It does not assume permission to wait underway, parse free-text timetables or infer station applicability.

## Reproduce the synthetic run

Build the navigation-query-tests executable and use a new directory for each fixture. No downloads or real vessel coordinates are involved.

```sh
build/navigation-query-tests --routing-fixture ./fixture
build/chartplotter --prepare-routing -.01,-.01,.01,.01 --cache-dir ./fixture
build/chartplotter --route-from -.01,0 --route-to .01,0 --cache-dir ./fixture \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --minimum-ukc .5 --route-alternatives 2 --route-export passage.gpx --route-report report.json
```

A local Debian amd64 run using GCC 14 without optimization took 0.18 s for preparation, 0.19 s for two 1.230 NM passages and 0.16 s for GPX revalidation. Timings include CLI startup. Peak routing process RSS was 43,808 KiB. The feature, outline and navigation databases were 94,208, 8,192 and 49,152 bytes respectively, excluding SQLite sidecars. These tiny synthetic inputs do not establish regional or Raspberry Pi performance.

The SDK examples build individually using `cmake -S examples/automatic-routing -B example -DCMAKE_PREFIX_PATH=/path/to/sdk`. Run `cmake --build example` then `example/automatic-routing ./fixture -.01 0 .01 0`. Each takes a cache path followed by start longitude, start latitude, destination longitude and destination latitude. For routing-with-sqlite use the feature file path instead, and for routing-with-prepared-packs use the pack registry directory. For bridge-aware-routing append air draft in metres. For tide-aware-routing append the sounding datum and minimum level throughout the next hour. Example dimensions are illustrative.

The capture utility in tests/routing_capture builds against the installed SDL SDK and GDAL. Pass the fixture directory and an output PNG path. The BBN renderer draws the synthetic land feature from SQLite and the computed routes with an additional 35 m lateral margin.

![Two automatically generated detours around the synthetic island](images/routing-island.png)

## Data selection and preparation

RoutingDataPolicy defaults to allAvailable. It prepares configured local inputs offline through the existing chart processor. Use localCacheOnly to skip imports and use existing feature stores and mounted packs. Use installedOnly to skip the local store. The optional acquireMissing and refreshAndAcquire SDK policies use configured providers for bounded leg areas, honoring offline and packs-only settings. Automatic or NOAA acquisition requires explicit `request.acceptNoaaAgreement` after reviewing `storage().noaaAgreement()`. The acquisition probe checks the static corridor for missing coverage or depth evidence. It cannot discover every missing chart needed for a later detour or acquire forecasts. The CLI defaults to offline operation. GPX validation requires prepared data and rejects acquisition policies. Put the routing command first and pass each value as a separate argument. Viewer profile settings do not apply.

```sh
chartplotter --prepare-routing-cached --cache-dir ./fixture
chartplotter --routing-status --cache-dir ./fixture
chartplotter --verify-routing --cache-dir ./fixture
```

Without a bounding box, `--prepare-routing` runs the same bulk operation as `--prepare-routing-cached`. Bulk and regional preparation scan indexed candidates from the local store and the running engine’s mounted chart packs. Both batch geometry and reuse unchanged connectivity records and outlines. Search reads the required compact `routing.sqlite` in every mounted vector pack. Unsupported index tables do not authorize clearance. Status and verification report the writable index size in bytes and counts of outlines and triangles. Verification checks local SQLite integrity and record checksums. Use `chartplotter --verify-pack ID` to verify an installed pack.

An isolated straight two-vertex SpanFixed feature can qualify if its fixed height is resolved, the encoded horizontal clearance covers the whole span, the full vessel corridor stays off the ends and no operating conditions or associations are pending. The validator accepts an overhead cable only with a resolved safe clearance. Unconfirmed openings and aggregate bridge features remain blocked. Inspect the candidate's crossings for feature identities and clearance references.

## Inspection and time windows

Call `inspectSegment(candidate.id, index)` for the zero-based leg report or `explainFailure(task.handle().value().id())` after completion. The engine remembers the last 64 operations by weak reference. Retain the task or result while inspecting it. Recalculation retains mandatory stops and routing preferences. Supply the active leg and updated conditions after a delay. See [passage validity](routing/route-validation.md).

For `findDepartureWindows(request, intervals)` supply up to 24 independent UTC intervals for already indexed charts. Each must bound conditions for the entire trip. The planner tests each interval separately and reports the earliest eligible departure and latest departure that would fit the trip within it. A window cannot span two forecasts. Inspect the assumptions returned with each candidate.

## Rhine check

With an ELWIS Inland ENC cache, run the following probe in longitude,latitude order. Both points were selected from intersections of latitude lines with the charted fairway. The vessel is hypothetical.

```sh
chartplotter --route-from 7.59382932764072,50.307 --route-to 7.59118766586484,50.312 \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 1 --vessel-air-draft 3 \
  --cache-dir ./live-elwis --offline --route-report rhine.json
```

Cell 1W7RH580 edition 11 update 0 returned insufficient evidence at departure for DEPARE 1F306A6B70FF0088. The SDK reported DRVAL1 of 2.10 m against inland datum 34 and marked the observation uncertain. No route was accepted. A fairway alone cannot establish water depth. This run used a Debian amd64 development build. The command took 0.60 seconds with peak RSS 47,220 KiB. Bulk preparation of the three cached cells took 0.40 seconds and produced 269 reusable outlines in 909,312 bytes. Two malformed rings could not be simplified. The cache passed the SQLite and checksum checks. Source geometry remains mandatory for validation.

## Planning tools and local evidence

* `estimate(request)` computes the geodesic distance through all mandatory points and the still-water duration when speed is supplied. This estimate excludes detours.
* `coverage(request)` and `requiredData(request)` return cancellable facade query tasks. Wait on the task's operation and read its result. They examine indexed evidence on the direct itinerary, including the vessel corridor. The second also lists missing requirements and exclusion issues. Neither authorizes a route.
* `reachableArea(position, vessel, rangeNM, directions)` returns independently checked radial passages for 4–64 bearings, up to 50 NM. The default is 16 bearings out to 1 NM. Each blocked ray is refined up to ten times. Only the union of returned corridors was checked. Do not fill the space between rays or infer that no other passage exists.
* `RouteEditor` maintains a working list of coordinates with insert, erase, reverse, split, join, undo and redo. A split retains the common point on both sides. The last 64 edits are undoable. Validate the resulting points before using them. `saveWaypoint` and `waypoint` store and retrieve individual positions by name in navigation.sqlite.

Select `RoutingAlgorithm::dijkstra` to run a reference search without the A* heuristic. Other routing modes include `fastestPassage` (requires cruising speed, considers a constant current), `preferredChannels` (penalizes distance outside fairway polygons) and `greatestClearance` (penalizes proximity to buffered search boundaries including the search window). These are local graph preferences. For scheduled crossings see [opening spans and locks](#opening-spans-and-locks) and the [avoidance and waiting modes](routing/pathfinding.md). All variants retain the independent corridor check. Directional passages with unconfirmed traffic flow are excluded.

Use `--prepare-routing-radius longitude,latitude,radiusNM` for a bounding region around a point. Optional CLI time and current arguments use UTC Unix seconds, speed in knots, water levels in metres, and current components in m/s. The following example uses artificial bounds for the fixture.

```sh
chartplotter --route-from -.01,0 --route-to .01,0 --cache-dir ./fixture \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --cruising-speed 6 --routing-mode fastestPassage --departure-utc 1750000000 \
  --conditions-until-utc 1750003600 --minimum-water-level .2 --sounding-datum MLLW \
  --current-east .1 --current-north 0 --route-report timed.json
```

For overhead crossings also supply `--maximum-crossing-level` and `--clearance-datum`. CLI acquisition requires explicit `--routing-data acquireMissing` or `--routing-data refreshAndAcquire`. The offline flag always wins. Review the NOAA agreement before choosing `--accept-noaa-enc` for providers that require it.

## Additional viewer shortcuts

Hold Ctrl+Alt with each key. O starts at ownship with a fresh fix. P opens the list of saved profiles and M opens the choice of planning modes for the next calculation. I inspects a leg and the left and right arrows change the inspected leg. G toggles guidance for that leg. The viewer samples the live route state once per second. Exit guidance before selecting another plan. The translucent overlay approximates the corridor for display. Calculations use the metric corridor in the engine.

E copies the selected plan into the editor. Backspace removes the last point. Shift+click appends a point. R reverses, Z undoes and Y redoes. V validates the edited points using the selected profile. Reviewing or editing does not send steering commands.

## Revision checks and saved history

Call `needsRevalidation(candidate)` on the same engine before reusing a result. This checks mounted pack activation, the local feature store's connection and revision, and expiry of the applicable interval. A revision change anywhere in the local store can invalidate a plan. Guidance rejects stale candidates. This assumes read-only pack files stay immutable within their registered revision. Live navigation still requires checking the latest conditions, including departure time, forecasts and ownship uncertainty.

`savePlan(name,result)` writes the candidates, GPX geometry, leg details, clearance minima and source identities in one SQLite transaction. `saveSession(name,candidate,leg)` stores the selected passage with its active leg. `loadPlan(name)` returns the points, historical minima, sources and any recorded leg. Restoring this history does not activate guidance. Revalidate with the current vessel, charts and applicable environmental assumptions. The viewer saves a session when guidance is on.

## Synthetic benchmarks and gallery

Run `bash tests/routing_benchmark.sh build results` on Linux with GNU time. Use a new output directory. Each command starts a separate process. JSON in that directory includes the engine's elapsed milliseconds and counters. The island search used 61 vertices, 487 visibility checks and five validations including endpoint checks. The equatorial tests each used one depth polygon in a 77,824-byte feature store. They measure direct validation without detour search. Results below are single local Debian amd64 runs with GCC 14, -O0 and no simulated hardware.

| Case | Engine ms | Process s | Peak process KiB |
|---|---:|---:|---:|
| Island, two alternatives | 51 | 0.19 | 43,808 |
| Independent GPX check | 27 | 0.16 | 43,560 |
| Open water 5 NM | 17 | 0.10 | 43,380 |
| Open water 20 NM | 16 | 0.13 | 43,456 |
| Open water 100 NM | 53 | 0.15 | 43,704 |
| Open water 300 NM | 47 | 0.13 | 43,812 |

The following runs require an island detour. Each synthetic store has four 77,824-byte shards and an 86,016-byte root database. Each exported GPX passed a second validation in a fresh process. These small feature sets exercise geographic extent and partitioning. Dense coastal ENCs can have very different costs.

| Nominal trip | Engine ms | Process s | Peak process KiB | Vertices | Search regions | Visibility checks |
|---|---:|---:|---:|---:|---:|---:|
| 5 NM | 63 | 0.13 | 44,228 | 100 | 2 | 736 |
| 20 NM | 103 | 0.18 | 44,556 | 132 | 3 | 1,116 |
| 100 NM | 384 | 0.52 | 44,080 | 428 | 11 | 3,709 |
| 300 NM | 578 | 0.69 | 44,748 | 1,168 | 31 | 10,190 |
| 80° N | 51 | 0.13 | 44,692 | 58 | 1 | 393 |
| Antimeridian | 48 | 0.14 | 44,564 | 61 | 1 | 446 |

These BBN offscreen captures use the installed SDL adapter, synthetic chart features read from SQLite and candidate geometry computed by the SDK. The test renders a frame while the calculation runs. The tilted example uses a rotated chart without terrain data. The tide example assumes a supplied lower water level for the whole passage.

| Scenario | SDK rendering |
|---|---|
| Viewer leg inspection | [viewer](images/routing-viewer.png) |
| Synthetic 3D terrain with island detours | [relief](images/routing-relief.png) |
| Two drafts crossing a shoal | [shoal](images/routing-shoal.png) |
| Air draft and fixed span | [bridge](images/routing-bridge.png) |
| Chart datum and higher water | [tide](images/routing-tide.png) |
| Uncovered destination | [gap](images/routing-gap.png) |
| Fairway preference | [channel](images/routing-channel.png) |
| Crossings around a wreck | [wreck](images/routing-wreck.png) |
| Tilted island routes and corridors | [tilt](images/routing-tilt.png) |

```sh
cmake -S tests/routing_capture -B capture -DCMAKE_PREFIX_PATH=/path/to/sdk
cmake --build capture
for scenario in island shoal bridge tide gap channel wreck tilt relief; do
    build/navigation-query-tests --routing-fixture "./test-$scenario" "$scenario"
    capture/routing-capture "./test-$scenario" "$scenario.png" "$scenario"
done
capture/routing-capture ./test-island viewer.png viewer
```

The viewer case exercises the application's RoutePlanner on the offscreen surface. It selects the two endpoints, accepts the checked proposal, inspects the second leg, saves it, reverses it, validates the reversal and reloads the saved geometry. It uses viewer-test.sqlite inside the fixture directory and replaces the fixture's default profile and viewer route. This test does not synthesize touch or pointer events.

## Additional source checks

A USACE Inland ENC download near St. Louis prepared U37MO000 edition 27 update 1 and U37UM155 edition 102 update 1. The chart reader reported incomplete national attributes. A local offline check used two vertices on U37UM155's RECTRC.

```sh
chartplotter --route-from -90.183826,38.615241 --route-to -90.18201,38.620146 \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 1 --vessel-air-draft 3 \
  --cache-dir ./live-usace --offline --route-report mississippi.json
```

The engine rejected departure on DEPARE 02296070AC2F0001 because the query marked DRVAL1 of 2.74 m against inland datum 31 uncertain. These are raw chart attributes, not verified available depths. Local Debian amd64 preparation took 2.70 s with 89,732 KiB peak RSS. The verified outline file was 12,095,488 bytes for 1,629 outlines. The negative passage check took 4.65 s and 58,896 KiB. Neither this nor the Rhine run establishes real-world clearance.

The [IHO S-164 test data](https://github.com/iho-ohi/S-101-Test-Datasets/tree/main/S-164/TestDataSets) were indexed separately with the released Trixie 1178 build of Chartplotter because the system GDAL 3.10 lacks its S-101 driver. The routing build then read those SQLite shards offline. On 10100AA_SAFCO edition 1 update 0 a short artificial passage from (-104.93, 39.611) to (-104.92, 39.611) returned unresolved DepthArea 270 at departure. The SDK query showed a 50 m lower bound but no resolved sounding reference. With the same longitudes and latitude 39.91, 10100AA_NAVHZ edition 1 update 0 returned UnsurveyedArea 335. These are conformance test coordinates, not real geographic passages. No IHO data are included here.

### Local S-57 topology check

The [GDAL 1B5X02NE test cell](https://github.com/OSGeo/gdal/blob/master/autotest/ogr/data/s57/1B5X02NE.000) has SHA-256 `ec45b93ffaf90d62f24ee698b867f549f9e566371a6236b783a96d343971a3dc` for the version tested. With the portrayal catalogue already installed, prepare that local file, disconnect and use only the resulting cache.

```sh
chartplotter --prepare-only --cache-dir ./sample --offline ./1B5X02NE.000
chartplotter --route-from 60.9812,-32.494 --route-to 60.9827,-32.4964 \
  --cache-dir ./sample --offline --vessel-beam 3 --vessel-length 10 \
  --vessel-draft 1 --vessel-air-draft 5 --minimum-ukc .5 --route-export sample.gpx
chartplotter --validate-route sample.gpx --cache-dir ./sample --offline \
  --vessel-beam 3 --vessel-length 10 --vessel-draft 1 --vessel-air-draft 5 --minimum-ukc .5
```

Both commands returned a 0.163 NM candidate. Edition 1 update 0 has a lower bound of 2 m in DEPARE FFFF7F4F0F8002D3, referenced to datum 23. The test vessel had 1 m under the keel. This is a software test cell from 1998 and has no navigational use.

S-57 stores the intermediate vertices of an edge separately from its two connected nodes. The query resolves the endpoints in the same chart generation, including straight edges with no intermediate vertices. Missing nodes or ambiguous quality prevent validation. A query resolves up to 1,024 distinct S-57 boundary edges per feature, or 2,048 for restricted areas (RESARE), subject to the available memory budget.

## Best scale and activity restrictions

NOAA charts the same water at several scales. A small-scale chart draws land, shores and depth areas in rough outline, so its land can lie over a channel that a harbor chart shows in detail. At each place the largest-scale chart with a real survey decides, as on an ECDIS.

A cell decides where all of these hold:

* its own coverage, without exclusions, and one of its depth areas
* a survey area (M_QUAL) with CATZOC 1 to 4
* NOAA cache provenance, producer 550, version and fingerprint, depths in metres, and the same sounding datum (12 or 25) as the chart it overrides
* no newer edition or update of the same cell, including one whose exclusions remove the water

There it overrides these features of smaller-scale cells: land, coastline, shoreline construction, pontoons, depth areas, dredged areas, contours, survey quality, unsurveyed areas and areas where the chart says that it leaves out dangers. A bridge or cable is overridden only if the detailed cell has one of the same kind at that place.

**Everything else stays in force from every chart**: soundings, wrecks, rocks, obstructions and restrictions. Where no detailed cell qualifies, the smaller scale still decides. Overlaps are never averaged. Each candidate lists the overridden features and the deciding cell in `overviewReplacements`, also in the CLI report. Recheck after changing the vessel, corridor, chart data or water level.

Some cells have caution areas with a note such as "Most features, including bathymetry, are omitted in this area". A route cannot cross such an area on the word of that cell.

### Rules along the passage

Many regulated areas forbid an activity and not the passage. They no longer block the route. The candidate lists them in `advisories`, with the name and note of the chart, and the viewer shows them under **Cautions**. A regulation with the same text on several charts is listed once. **Read them before you go.**

| Charted | Result |
| --- | --- |
| Entry prohibited (RESTRN 7), area to be avoided (14) | Blocked |
| Entry restricted (8) | Advisory, avoided where there is other water |
| Other restrictions of a regulated area, e.g. anchoring, fishing, discharge, wake | Advisory |
| Discharge, wake, stopping or speed (13, 16, 17, 25, 27) in an anchorage, fishery zone or any other area | Advisory |
| Only anchoring, fishing or work on the seabed in such an area, e.g. a cable area | On the chart only |
| Regulated area without a restriction code but with a note | Advisory, avoided where there is other water |
| Regulated area without either, unknown codes, military areas, dumping grounds, traffic separation, one-way fairways | Not verified |
| Caution and precautionary areas | Advisory, avoided where there is other water |

When a rule requires confirmation, the viewer shows **Check first** and identifies the chart cell when available. **Incomplete data** can indicate an unassessed survey (`M_QUAL`) or a chart that omits dangers (`CTNARE`). Check the cited cell and install detailed coverage for the entire passage. **Blocked** with `LNDARE` can mean the selected point or part of the required corridor overlaps charted land. **Move to water** changes the endpoint only when you select it.

### Haverstraw to western Long Island Sound

On overlapping NOAA cells the regional planner tries a course using detailed chart coverage first. It can fall back to the grid search. In balanced mode the first regional proposal favors a higher adjacent fixed span of the same bridge when it is at least as wide. The planner also checks for this option on direct trips up to 10 NM. A lower opening may still qualify if the higher one is unreachable. Checking an existing GPX preserves its coordinates.

The [offline pack test](routing/regional-validation.md#installed-noaa-east-pack-with-the-boat-form-allowances) checks the main Cuomo Bridge spans, the detour around the Battery and a GPX round trip with the boat form allowances. Depth and required depth are in metres. The distance beside **Move to water** is the horizontal distance to a suggested position.

### Narrow channels

**Nearby depth** means the shallow area is beside the selected position.
**Offset** measures how far away it is. **Checked radius** shows how far
the endpoint check extends. Open **Clearance** to review the allowances.
**Each side** includes half the beam, lateral clearance, GPS and chart
uncertainty, cross-track tolerance and a small geometry allowance.
Turns include room for the bow and stern to swing.

Use **XTE ±** to enter the distance off the leg you can maintain.
**Set XTE** previews 3 m (9.8 ft) if the current tolerance is larger.
The profile changes only after **Save**. The same limit applies during
guidance. Use it only if you can hold that track. This leaves the GPS,
chart uncertainty and depth checks in place. See the
[ICW tests](routing/regional-validation.md#atlantic-intracoastal-waterway).

### Haverstraw to Westbrook

This trip leads down the Hudson, around the Battery, through Hell Gate and along Long Island Sound. The direct line crosses land.

```sh
chartplotter --route-from -73.960,41.217 --route-to -72.466,41.253 \
  --vessel-length 10 --vessel-beam 3.3 --vessel-draft 2 --vessel-air-draft 16 \
  --minimum-ukc 0.5 --minimum-overhead-clearance 1 --minimum-lateral-clearance 2 --cross-track-limit 10 \
  --cache-dir cache --offline --route-export sound.gpx --route-report sound.json
```

With the NOAA cells of December 2026 the engine found and validated a passage of 116 NM under 12 charted bridge spans and cables, in 45 s on a 4-core x86-64 virtual machine. The lowest charted depth was 3.0 m. A separate script compared the track with the original cells, always with the largest scale at each place. It found sufficiently deep charted water over the whole corridor, no isolated danger in it and no bridge below the mast. This is a software check and no passage guidance.

### Reproduce the Lake Michigan check

Use an offline cache prepared under the [NOAA ENC User Agreement](https://charts.noaa.gov/ENCs/Agreement.shtml). The test used US5CHIJM edition 1 update 2, US4IL1XY edition 2 update 3 and US2GRLAB edition 1 update 2. Check the actual editions in the report when repeating this exercise.

```sh
chartplotter --route-from -87.5759,41.88645 --route-to -87.5720,41.88645 \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --minimum-ukc 0.5 --cache-dir cache --offline --route-export detour.gpx --route-report detour.json
chartplotter --validate-route detour.gpx --cache-dir cache --offline \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --minimum-ukc 0.5 --route-report verification.json
```

The unmodified straight segment intersected WRECKS 02260BE308CD21E3 in US4IL1XY. The engine generated a three-point 0.1753 NM detour. Adding `--minimum-lateral-clearance 10` to both commands produced and validated a four-point 0.1764 NM detour. Both reported a minimum 7.3 m charted lower bound under static test assumptions. These observations apply only to the tested chart revisions and hypothetical profiles. They are software checks and provide no operational passage guidance.
