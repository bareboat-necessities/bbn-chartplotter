# Geographic queries

On builds with the feature database, Ctrl+G opens the center, cursor and boat tabs. Ctrl+D expands nearby chart observations and Ctrl+L toggles the land line. The same switches are in Layers. Touch crosshair mode uses the viewport center. The coordinate transformation uses the chart plane.

## Application integration

Use the [public query API](facade/queries.md) for one-off lookups. For the three live contexts, call `queries().enableContexts()`, update the cursor through `navigation().setCursor()` and consume [context updates](facade/navigation.md). SDK `GeoPosition` values take latitude first.

## Internal workers

The engine uses `navigation/geography.hpp` on a worker with a read-only FeatureStore. geography returns per-dataset observations for an arbitrary GeoPoint (longitude first). A 250 m search retains at most two distinct sounding locations with matching units and known matching datum for a pair. A single sample remains a single reference. Nearby minimum is neither a guaranteed point depth nor a safe clearance. Check the uncertainty flags. Depth areas and hazard observations are separate. These results keep the chart's own units. The panel converts them with `navigation::displayDepth` to the selected sounding unit, rounding toward the shallower value. A depth without a known unit is shown as charted. The panel gives S-57 datum codes their short names, such as MLLW. Other codes appear as a number, such as datum 31. Distances stay in metres and nautical miles. Never add a prediction without verified datum and applicability.

Contexts coalesces center, cursor and boat requests. Each context checks land at most once per two minutes, retaining UTC completion and the original query position. A changed position suppresses the old line. nearestLand searches indexed LandArea and Coastline geometry out to 64 km. The indexed vector charts may be incomplete. When no indexed chart covers the position and there is no vector shore result, Contexts uses the shared world coastline mesh. This coarse fallback uses projected triangles and is always flagged incomplete. Raster pixels and terrain are excluded. Straight-line obstruction checks cannot establish water connectivity.

Use navigation/water.hpp with a shared hydro::Scene and a UTC second for arbitrary station queries. Water keeps the scene alive for the referenced series. Tide references are ordered by distance among prepared, valid series within 50 km. A clear indexed path is preferred over unknown coverage (shown as a question mark). A detected barrier excludes the station. Current estimates require an unobstructed covered path or an exact match. Complex channels can still be misclassified. These are station values, with no correction for local water levels.

Background preparation visits a fresh offscreen boat before the viewport when both areas need data. A change of about 0.02 degrees requests a new area. Both areas use the same bounded station count per product. The panel shows UTC predictions separately from charted depths.

For repeated queries use one `navigation::GeographicCache` per worker, constructed with a longer-lived FeatureStore. The depth and shore lookups each retain up to four exact positions. A change to either SQLite catalogue invalidates entries. Cache hits retain the original evaluation time. New coordinates require a new evaluation. Contexts enforces its independent two-minute shoreline interval even during movement.

Pass a published Snapshot to `Contexts::boat` to update the vessel. An invalid or stale fix removes the active boat coordinates and relative bearings. The Boat tab can still show the last known position with its fix status. The SDK retains the last known position separately when the feed is cleared. An in-flight depth or station calculation is cancelled when its position changes. Shore searches run on their own two-minute schedule and retain their original position and UTC completion timestamp. Run `build/context-tests --wait-for-refresh` to exercise a full interval.
