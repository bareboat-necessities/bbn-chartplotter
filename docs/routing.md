# Offline passage planning

Build with the SQLite feature database enabled. Start an engine with the local cache directory or an explicit feature database. A validation task needs no surface, display or event loop.

```cpp
bbn::chart::RoutingProfile vessel{.lengthMeters = 10, .beamMeters = 3, .draftMeters = 2,
    .airDraftMeters = 14, .minimumUnderKeelClearanceMeters = 0.5};
auto task = engine->routing().validate({{0, -0.01}, {0, 0.01}}, vessel);
auto result = task.waitForResult();
if (result && result.value()->hasValidatedRoute()) {
    auto xml = bbn::chart::writeRouteGpx(result.value()->preferred());
}
```

SDK coordinates above are latitude then longitude in degrees. These synthetic coordinates have no navigational significance. Supply all four positive dimensions. Allowances default to zero. Set them for the vessel, survey and operating conditions. Call `cancel()` on the task to request cancellation. Inspect the operation handle for scheduling errors. Wait on the host thread, outside engine worker callbacks. In a long-running host subscribe to OperationCompleted, OperationFailed and OperationCancelled and dispatch with `processEvents()` until the batch has received its terminal events. Waiting for a result can return before event publication. If the queue fills, wait for notification, dispatch and retry scheduling.

```sh
chartplotter --validate-route test.gpx --cache-dir ./cache \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --minimum-ukc 0.5 --minimum-lateral-clearance 3 --route-report report.json
```

The routing command must come first. Supply one GPX route with 2–2048 points. Output uses longitude then latitude. Exit 0 indicates a candidate. Exit 3 means no candidate was verified and includes validation errors and exhausted searches. Inspect the report status and issues to distinguish them. Other nonzero codes indicate command or I/O errors. This CLI example assumes zero squat, motion, turning radius and position, depth and height allowances. Use RoutingProfile to configure those allowances. Resolved chart accuracy still applies.

## Interpretation

The validator uses the mounted chart packs and local feature store, including shards. It checks the geodesic corridor against the original indexed vector features. It intersects depth areas with their own cell coverage after removing exclusions. It retains adverse observations across overlaps. Modeled data, CM93 and individual soundings cannot establish continuous depth. The minimum reported UKC subtracts draft, squat and motion from the lower charted bound. Required clearance and depth uncertainty are additional acceptance thresholds. For each observation the validator takes the maximum of the configured vertical allowance and the resolved chart accuracy, including applicable survey areas. It rejects ambiguous accuracy and horizontal uncertainty outside the configured corridor allowance. A local datum (code 24) is scoped to its source generation and metadata origin. Equal codes from unrelated local references cannot establish continuous clearance.

The footprint encloses all headings about the vessel centre using the half diagonal plus allowances, turning radius and geometric tolerance. Turn tangent distances must fit adjacent legs. This conservative bound can reject narrow passages. A restriction, bridge without independently verified span, or unconfirmed gate blocks acceptance. Water levels, currents and operational windows are outside this static assessment. Only charted conditions and supported feature classes are checked. Survey metadata and regional restrictions may be incomplete. Revalidate after updates and before use. A candidate is for planning only and cannot guarantee safe passage.

## Generate a passage

```sh
chartplotter --route-from -0.01,0 --route-to 0.01,0 --cache-dir ./cache \
  --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
  --minimum-ukc 0.5 --route-alternatives 2 --route-report route.json --route-export route.gpx
```

CLI coordinates are longitude,latitude. Repeat `--route-via` in travel order. GPX exports the preferred passage. The SDK offers `calculate(start,destination,vessel)`, `calculate(start,destination)`, `calculateTo(destination)` and `calculateVia(start,via,destination)`. The last three use navigation dimensions. Supply an explicit RoutingProfile for nonzero margins. A current valid fix is required for calculateTo.

A direct passage is checked first. For detours the planner expands the search corridor from 250 m to 90 km, projects features around each leg midpoint and constructs a visibility graph inside buffered water. A* minimizes projected distance in balanced and shortestDistance modes. The fewestTurns mode adds a 100 m cost per leg. Repeated searches penalize previously used edges to seek alternatives. Every returned candidate passes a separate query and validation. The search is bounded to 32 via points, 1–5 requested candidates, 2048 graph vertices and 250000 visibility checks per segment per expansion. These limits, projection errors, waypoint placement and conservative obstacle buffers may hide feasible routes. Search exhaustion does not establish unreachability.

## Storage, viewer and guidance

Add `--save-vessel-profile default` to a route command with explicit vessel settings to save a viewer profile. Subsequent CLI requests can use `--vessel-profile default` in place of dimensions and margins. Saving under an existing name replaces the item. Profiles and route points live in navigation.sqlite under the user data directory, separate from the disposable chart cache. SDK hosts can override `options.storage.navigationDatabase`. The SDK returns saved points for fresh validation, never a stored clearance decision.

In the viewer, Ctrl+click marks departure, then destination. Use Ctrl+Shift+click for intermediate points. Ctrl+Enter uses the chart centre and Shift adds a via point. Ctrl+Tab cycles alternatives. Ctrl+S saves the selected plan as `viewer`. Ctrl+Esc cancels or clears the plan. No plan is automatically activated. The viewer needs prepared SQLite chart features and the named default vessel. Keyboard shortcuts require a keyboard.

Call `routing().guidance(candidate, activeLeg)` with a zero-based leg index to read guidance from a fresh fix. Cross-track (positive to starboard) and along-track distances use a spherical approximation. Time to the waypoint assumes constant positive velocity made good. The caller controls leg changes.

Detour searches reuse simplified geographic outlines in the cache's routing.sqlite. Geometry is keyed by source fingerprint, WKB hash and generator table version, independent of vessel. Read failure falls back to source geometry. To warm this cache for a small region, use `chartplotter --prepare-routing west,south,east,north --cache-dir ./cache` with decimal degrees. Rebuilds leave obsolete outline entries until the disposable file is removed. The outline cache does not replace a feature database or store a complete regional graph.
