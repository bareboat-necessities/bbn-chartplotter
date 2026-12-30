# Interpretation and unsupported cases

A validated candidate is a planning proposal under the reported inputs.
Verify current notices, chart corrections, tide and gauge readings, bridge
operations, local rules and traffic before use. No route drives an autopilot.

* A nonzero turn can avoid the intersection of straight legs. Straight-leg
  guidance is unavailable for multi-leg plans with positive turning radius.
  Use the checked maneuver geometry when reviewing a proposal.
* Advisories do not block a route. Whoever plans it must read them. Notes of
  the chart are shown as written and are not interpreted, apart from the cases
  in [crossings](bridge-clearance.md) and
  [omitted detail](../routing.md#best-scale-and-activity-restrictions).
* The best scale rule applies to NOAA cells only. Charts of other producers
  keep every adverse observation, also from an overview.
* Aggregate bridge lines, free-text operations, unconfirmed openings, unsafe
  cable clearances and deficient pier geometry cannot establish a passage.
* An object can have a position that is not on the globe, for example at a
  latitude of 95 degrees. It can be anywhere on its chart, so it blocks every
  route there when its type matters for navigation. The import names the chart.
  An older feature index lacks such objects without a warning, also after a new
  import of the same file. [Rebuild](../feature-storage.md#format-and-rebuild) it.
* S-57 and supported S-101 depth and crossing objects require resolved
  attributes and coverage. National Inland ENC semantics remain partial.
  Modeled bathymetry cannot fill sounding or coverage gaps.
* Bounded search may lack a sufficiently large planning area or a feasible
  proposal for the exact turn geometry. A failed search
  is inconclusive. No global shortest path or best departure is guaranteed.
* Two waters without a connection can share a cell of the coarse map. When the
  search closes the way from one of them, the other can lose its way through
  the same cell too.
* Geographic forecasts use externally certified envelopes. The geographic
  search does not infer waits, transfer levels across dams or recover missing
  local datum transformations. Current components are constant within each
  certified segment. A station's proximity alone gives no authority to use it.
* GPX preserves waypoint positions. It does not transport an independent
  clearance assessment, active profile or live forecast. Revalidate after
  import or editing.
* See the [regional results](regional-validation.md) for actual evidence
  and [benchmarks](benchmarks.md) for measurement conditions. Performance
  on Raspberry Pi hardware and operational NOAA pack connectivity have
  not been established by these measurements.
