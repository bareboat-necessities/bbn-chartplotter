# Navigation supplied by the host

See the [working example](../../examples/navigation-feed/main.cpp). Call `navigation().update()` with a `NavigationState`, including a fix quality and a UTC timestamp. A missing timestamp uses the receipt time. Speed is in knots, headings and courses are degrees clockwise from north, magnetic variation is positive east, and horizontal accuracy is in metres. Vessel dimensions and offsets are metres. Positive antenna offsets lie forward and to starboard of the vessel center. The outline uses those offsets when heading and dimensions are available.

`Vessel::antennaElevationMeters` measures the GPS antenna relative to the vessel’s waterline. Positive values are above water, negative values are below, and zero is exactly at the waterline. Leave the field unset if unknown. It is independent of air draft, horizontal fix coordinates and altitude above a geodetic datum.

The feed rejects invalid coordinates, nonfinite fields, negative speeds and older position times. A repeated timestamp does not refresh the freshness clock. The default stale timeout is ten seconds. clearFix resets the time watermark and retains the last known good position. snapshot returns a copy and computes age on the caller's clock. Check `snapshot.stale`, `snapshot.state.fix` and `snapshot.state.position` before using the coordinates. The gray last-known symbol is historical.

Call setOrientation to choose north, course, heading or manual rotation. The native orientation filter preserves rotation if it lacks the required data. For course up it requires a fresh fix and at least 0.5 m/s of speed. Heading uses true heading, with magnetic heading plus variation as fallback. Smoothing, predictor and look-ahead take chrono durations. Following a vessel moves the view at the next update. centerOnBoat is a one-time camera action and returns unavailable without a current fix. Use setRangeRings with radii in metres.

Use queries().enableContexts() once on the owner thread to activate the existing geographic and water workers. Feed cursor positions with setCursor. The next rendering().update submits screen center, cursor and boat locations, including in a data-only session. Subscribe to ContextUpdated and read context(Context::ownBoat), context(Context::screenCenter) or context(Context::cursor). The first snapshot may lack observations. Check sampled, unavailable, incomplete and coverage. The native throttling rules for shoreline and geographic updates still apply. Disable the workers before changing their database or provider, then enable again.

When contexts are enabled, the hydro worker supplies tide and current layers. Heights are in metres relative to the station datum. Current arrows show direction of flow and speeds in m/s. The markers update when new predictions arrive or the minute deadline is reached.

## Request a passage

The [installed headless example](../../examples/headless-routing/main.cpp)
uses the public facade and a data-only engine. Set the active profile once
after [configuring a vessel](../routing/vessel-profiles.md).

```cpp
auto created = chart_api::chart::Engine::create(options);
if (!created) throw std::runtime_error(created.error().message);
auto engine = std::move(created).value();
engine->start().value();
auto &routing = engine->routing();
routing.setActiveProfile("cruising-yacht").value();
auto task = routing.calculate(start, destination);
auto result = task.waitForResult();
if (result && result.value()->hasValidatedRoute()) {
    const auto &route = result.value()->preferred();
    // Consume route.waypoints, route.legs and the validated maneuver geometry.
}
engine->shutdown();
```

For an event loop, check `task.handle()` for submission errors and retain the task. Match its operation ID to the terminal event, then use `task.result()` without blocking. It returns `invalidState` while an accepted task is pending. Check both operation errors and result issues. Supply a full request for
[environmental planning](../routing/environmental-routing.md). If chart or
vessel settings change, rerun the [validity checks](../routing/route-validation.md).
The host selects the active leg and must explicitly accept any replacement.

Use `routing.prepareRadius(center, nauticalMiles)` to prepare the bounding box of a local area. It accepts a positive radius through 500 NM and latitudes from −85° to 85°. Routing uses vector charts and skips installed raster packs. The water maps guide the search. Only a validated candidate can enter guidance. Show `advisories` for a candidate and keep any `unverifiedSketch` or `nearbyWater` on failure strictly for display. See the [routing guide](../routing.md) for coverage and clearance limits.

## Drafts and GPX

Choose `storage.navigationDatabase` before creating an engine to isolate vessel profiles, marks and saved routes from other sessions. The default is the user's navigation database, separate from the disposable chart cache. Use `saveDraft` without a revision to create a named draft and supply the revision from `draft()` when replacing it. `readGpx` preserves labels and independent marks. Apply the route to a `RouteEditor` and call `validatePassage(editor.points(), request)` before use. `writeRouteGpx` includes chart cautions for a candidate. GPX descriptions never establish chart evidence.

## Follow a validated passage

Call `routing.startGuidance(candidate.id, activeLeg)` with the zero-based leg index. Read `engine->navigation().snapshot().route` after position updates. It contains the active revision, leg, target, fix status and validity. Positive cross-track distance is to starboard. Live arrival estimates depend on closing speed and can disappear when the fix expires. Keep the planned arrival separate.

Subscribe to `RouteNavigationEvent` for transitions. If `historyLost` is set, read a fresh snapshot. After the operator reviews arrival and any required hold, pass the reviewed revision and leg to `routing.confirmNextLeg(revision, leg)`. The host can suspend, resume or stop guidance. See [tracking limits](../routing.md#storage-front-end-and-guidance).
