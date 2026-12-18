# Geographic queries

On builds with the feature database, Ctrl+G opens the center, cursor and boat tabs. Ctrl+D expands nearby chart observations and Ctrl+L toggles the land line. The same switches are in Layers. Touch crosshair mode uses the viewport center. The coordinate transformation uses the chart plane.

Use navigation/geography.hpp on a worker with a read-only FeatureStore. geography returns per-dataset observations for an arbitrary GeoPoint (longitude first). A 250 m search retains at most two distinct sounding locations with matching units and known matching datum for a pair. A single sample remains a single reference. Nearby minimum is neither a guaranteed point depth nor a safe clearance. Check the uncertainty flags. Depth areas and hazard observations are separate. Never add a prediction without verified datum and applicability.

Contexts coalesces center, cursor and boat requests. Each context checks land at most once per two minutes, retaining UTC completion and the original query position. A changed position suppresses the old line. nearestLand searches indexed LandArea and Coastline geometry out to 64 km. The indexed vector charts may be incomplete. No raster pixel extraction, terrain depth substitution or world coast fallback is performed. Straight-line obstruction checks cannot establish water connectivity.
