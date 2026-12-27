# Interpretation and unsupported cases

A validated candidate is a planning proposal under the reported inputs.
Verify current notices, chart corrections, tide and gauge readings, bridge
operations, local rules and traffic before use. No route drives an autopilot.

* A nonzero turn can avoid the intersection of straight legs. Straight-leg
  guidance is unavailable for multi-leg plans with positive turning radius.
  Use the checked maneuver geometry when reviewing a proposal.
* Aggregate bridge lines, free-text operations, unconfirmed openings, unsafe
  cable clearances and deficient pier geometry cannot establish a passage.
* S-57 and supported S-101 depth and crossing objects require resolved
  attributes and coverage. National Inland ENC semantics remain partial.
  Modeled bathymetry cannot fill sounding or coverage gaps.
* Bounded search may lack a usable portal, a sufficiently large planning
  area or a feasible proposal for the exact turn geometry. A failed search
  is inconclusive. No global shortest path or best departure is guaranteed.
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
