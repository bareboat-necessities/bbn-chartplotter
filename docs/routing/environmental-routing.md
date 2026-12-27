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

## Scheduled waiting

An application may supply up to eight `RoutingRequest::holdingOptions`.
Each authorizes a specific duration at one exact intermediate waypoint.
Provide the authority, UTC interval and radius of a clear disk where the
vessel can safely maintain station under local current, operating and
traffic conditions. Set the point as a via to ensure it is visited.
Only unique intermediate occurrences qualify. The default has no waits.

The engine tests immediate passage and each single-stop timetable
independently. It requires a geographic water-level service and the
inbound leg's all-heading clearance disk to fit inside the authorized
area. The entire wait, including lateness, must fit both the inbound
forecast and the holding authorization. A leg containing an operating
passage cannot terminate in a wait. Later legs are evaluated at the new
entry times. This can find a later opening after a failed first arrival.
The planner does not chain multiple stops or infer anchorages.

Inspect `RouteLeg::waitAfterArrival` at the inbound waypoint. Its ETA is
the arrival **before** waiting. The monitor suppresses leg advancement at
this point. Confirm the actual end of the wait, advance the leg and
revalidate with the current fix and UTC. GPX warns of the omitted schedule.

The geographic candidate exposes its checked all-heading capsules as
`sweepAxis` and `sweepRadiiMeters`. Each radius applies to the segment
between successive axis points. A static gauge outside its certified reach
produces a missing-environmental-data issue in both `requiredData` and
passage validation.
