# Validated maneuver geometry

The waypoints are intersections of navigation legs. For a heading change θ
the entry and exit lie R tan(|θ| / 2) from that intersection. Each leg must
accommodate both adjoining tangents. The local fillet uses signed turns around
a centre one radius off the incoming course.

Straight translation uses a capsule of radius 0.25 + 1.001 × (half beam +
lateral allowance + chart uncertainty + position uncertainty + cross-track
limit), in metres.
The first and last axes extend by half the hull length for stern and bow.
The reference is the hull centre. Account for an offset reference in position
uncertainty.

`crossTrackLimitMeters` is the steering error that guidance accepts. Every
corridor, including turns and round ends, grows by the same distance, so a
position within the limit of a leg keeps the hull inside the checked area.
Guidance adds only a 0.25 m numerical tolerance. The straight capsule assumes
a hull aligned with the leg. Add lateral allowance for leeway and for the
swing of bow and stern while steering back to the track.

On a turn each chord spans at most ten degrees. Its buffer uses half the
diagonal instead of half the beam, plus R (1 − cos(half chord angle)) to
cover the arc between endpoints. This bounds every hull orientation during
the turn and can overestimate the inside sweep. A zero-radius turn retains
the full rotating hull at the waypoint. Metric predicates intersect original
chart objects and continuous area coverage along each capsule.

The candidate exposes the capsule endpoints and radii as `sweepAxis` and
`sweepRadiiMeters`. They are validation geometry, not steering commands.
GPX retains all waypoint intersections and describes nonzero turn requirements.
Revalidate imports using the same vessel. Straight-leg timing is an estimate.
Current-aware requests, turns over 1 km radius or tangent and large vessels
use the existing all-heading fallback. Search and planning surveys may still
overestimate the required width.

## Display and editing

The route editor and ruler use the same [WGS84 path sampler](../../src/ui/geodesic_view.hpp). The viewer resamples as the view changes and handles paths that cross the date line. Tap selection, waypoint insertion and drag previews follow the displayed path. The extra display vertices never become waypoints.

The viewer draws a shaded strip along the sampled leg or maneuver axis. Adjacent samples share a cross-section so they meet without overlapping round caps. This display approximation is separate from the engine’s swept-footprint checks.

## Synthetic captures

BBN rendered the following SQLite test fixtures with the offscreen SDL
adapter and software Vulkan. These are synthetic regression evidence.

| Passage | Capture |
| --- | --- |
| Island | [Rejected direct track](screenshots/direct.png) and [two alternatives](screenshots/island.png) |
| Vessel envelope | [Narrow channel](screenshots/narrow.png) and [25 m turn](screenshots/turn.png) |
| Profile changes | [Draft](screenshots/shoal.png) and [air draft](screenshots/bridge.png) |
| Other constraints | [Wreck](screenshots/wreck.png), [fairway](screenshots/channel.png), [coverage](screenshots/gap.png) and [water level](screenshots/tide.png) |
| Display | [Inspection](screenshots/viewer.png), [tilt](screenshots/tilt.png) and [3D relief](screenshots/relief.png) |

Run the capture instructions in [Routing](../routing.md) with the additional
fixture names `narrow` and `turn`. Use the island fixture for `direct` and
`viewer`. The captures show the corridor around the track. The straight extensions cover the bow and stern.

For multi-leg routes with positive minimum turning radius the viewer draws
the center track through the fillet when sweep geometry is available. The
straight-leg guidance API returns unavailable for those plans. A virtual
corner can lie on an obstruction well outside the validated path. Never
steer directly to such an intersection.

The CLI reports `sweepAxisLonLat` and `sweepRadiiMeters` for variable-width
queries. The ith radius belongs to the interval between axis points i
and i+1. The legacy `radiusMeters` is the straight-leg radius for those
queries. If expanded geometry would exceed the chart query section limit,
validation uses the original all-heading corridor and omits both arrays.
The section budget counts multiple sections on legs longer than 50 km.
