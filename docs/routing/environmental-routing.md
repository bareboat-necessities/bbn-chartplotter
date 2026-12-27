# Environmental routing

For a single certified area use RoutingRequest.conditions. Alternatively
provide a copyable RoutingRequest.environment callback. Set departure,
cruising speed and accountForTides or accountForCurrents. Any environmental
requirements in the vessel profile still apply.

The callback receives the leg endpoints, a conservative radius in metres,
UTC entry time and a stop token. It runs on the routing worker. Return
bounds valid for **every** point in the capsule over the entire declared
interval. Return an unavailable error for a gap. Keep captured data alive
for the lifetime of the candidate and any later recalculation. The service
must respect barriers, water connectivity and datum changes. A nearby
station across a causeway is insufficient.

Each call can supply the following inputs.

* A minimum water level in the sounding reference and a separate maximum
  level at crossings in their own reference. Include uncertainty in directly
  supplied bounds.
* An approved harmonic or prediction station via TideReference. BBN checks
  the installed offline series, identity, location, time coverage and
  supplied applicability radius. The operator must certify applicability,
  offsets and prediction uncertainty.
* East and north current components in m/s. The along-track speed accounts
  for the cross-current component. Unmaintainable tracks fail. An optional
  local speedThroughWaterKnots can reduce the cruising speed.
* Feature-specific opening confirmations and lock allowances. The
  confirmation must cover the entire declared interval, including delays.
  A transit allowance is charged on each affected leg.

The engine uses the previous leg's arrival as the next entry time.
Candidates retain legConditions, estimated arrivals and clearances.
A shared atomic forecastRevision counter can mark a candidate stale as
soon as the supplier replaces observations. Use immutable snapshots during
a calculation and increment the counter on replacement. Without a counter
the application must request revalidation after a source change.

For a failed direct passage the engine can test up to five chart-only
proposals against the geographic service. These seeds cannot establish
eligibility. The engine can miss passages that only become connected at
high water. A nonzero turn spanning different leg forecasts remains
conditional. The model has no automatic anchoring or implicit wait at a
bridge. See [window search](passage-windows.md).
