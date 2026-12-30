# Camera actions

Actions operate on the owner thread. Geographic positions use latitude and longitude in degrees. fitBounds accepts a west edge east of the east edge for a view crossing the antimeridian. fit and restore accept projected metres and logical pixel dimensions. A zoomAt magnification greater than one zooms in. For multi-touch gestures transform accepts the ratio of old to new finger separation and the old and new midpoints. Rotation and tilt deltas use degrees.

rememberHome records the current view. goHome restores it, while resetView fits the whole world. previousView and nextView traverse up to 64 saved views in each direction. transitionTo interpolates the shortest wrapped projected path over a monotonic duration. update advances it. cancelTransition leaves the current intermediate view in place.

Use registry for the built-in commands. state reports availability and enabled, checked and busy status. execute rejects a disabled command. Parameter identifies the required argument. For example, execute(ActionId::centerOn, GeoPosition{42, -70}) uses the same validation as centerOn. A type mismatch returns invalidArgument. openChart adds a local path and requests a reload. The next update applies pending source changes.

Call `fitWeather()` or execute `ActionId::fitWeather` to fit the last committed forecast, including one crossing the antimeridian. The registry disables this action until a forecast loads. Camera-only builds report the action as unavailable. Fitting leaves playback and layer visibility unchanged.

For measurement in a build with PROJ, use measure with a span of geographic vertices. The result contains the total ellipsoidal distance in metres, individual leg distances, initial and arrival true bearings in degrees, and the distance along a constant heading. Use destination for a direct WGS84 calculation. The viewer updates just the legs adjacent to a dragged point with measureLeg.

## Vector PDF

Use exportPdf(engine, request) for an asynchronous vector export through the same Chart 1, ENC and paper-layout implementation as chart-pdf. Set PdfRequest.output and select PdfSource::local with input set to an ENC path, PdfSource::noaa with an ID, PdfSource::url with a remote exchange set, or PdfSource::chart1 with optional panel and chart1Archive. Choose a positive scale denominator if needed. PdfLayout::paper supports tables, a tide station file and a magnetic reference point. PdfLayout::furnitureReference is a self-contained offline sample. The export uses the engine's portrayal and acquisition snapshot and runs on the operation worker. A running native PDF step can finish before cancellation takes effect.
