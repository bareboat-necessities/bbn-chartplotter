# Radar echoes on the Vulkan chart

**Planning draft for [issue #300](https://github.com/bareboat-necessities/bbn-chartplotter/issues/300).** This document proposes future work. The companion [front-end plan](https://github.com/bareboat-necessities/bbn-chartplotter-font-end/blob/docs/radar-overlay-plan/docs/radar/README.md) covers connections, radar screens and scanner controls.

A skipper comparing a return against a breakwater should see it stay registered while the vessel turns, the chart pans and the view tilts. The host supplies independent observations. The engine renders each at its observed geographic location. Losing radar must leave an ordinary chart usable.

## Ownership and integration

- Extend the [public chart SDK](../facade/README.md) with a dedicated full-build service, provisionally `engine.radar()`, and advertise availability through the existing capability mechanism. Keep vendor drivers, Signal K, Mayara, Protobuf, network discovery, recording and scanner commands outside the engine. The standalone viewer gains no radar control panel.
- The front end owns source choice, navigation quality, command authority, the standalone plan position indicator (PPI), alarms and target state. The engine draws registered echoes. Use [existing managed overlays](../facade/overlays.md) for selected target symbols, labels and geographic guard zones supplied by the host. Keep raw returns separate from chart objects, depth queries, routing, packs and persistent caches.
- The [full SDK](../facade/getting-started.md) should allow data validation and deterministic tests without a display. Keep `CHART_API_CAMERA_ONLY` free of radar rendering dependencies, following the weather service precedent. Report unavailable rendering explicitly. Do not promise a picture from a camera-only build.

## Shared contract for radar overlays

Proposed version 1 of the BBN contract. It is independent of the upstream API version. Both repositories must agree on these semantics before the front end pins the engine. The engine owns the public C++20 types. The front end translates into them once. Neither side should maintain a second wire schema for this boundary.

| Item | Agreement |
| --- | --- |
| Identity | The host assigns a source ID scoped to server, radar and range channel. Each session has an increasing generation. Reconnect, replay seek, range, grid or legend change starts a new generation. Clear old rows before the first new one. Reject late work from retired generations. |
| Source description | Angular slots per turn N, maximum samples per spoke, sparse sampling flag, indexed legend and live or replay mode. Carry normal return levels, transparent no-return, approaching, receding, history and target border when available. |
| Each spoke | Relative slot in [0, N), optional true-bearing slot in the same grid, range to the last sample in metres, actual sample count and owned bytes. Slot zero means bow or true north respectively. Angles increase clockwise. A present zero is valid. |
| Time and place | Optional observation time in Unix milliseconds, local monotonic receipt time, optional WGS84 antenna position in named latitude and longitude degrees, and provenance for supplied or derived values. The host supplies a monotonic validity deadline bounded by echo and navigation age. Never extend it on repaint. |
| Display | Per-source visibility, opacity from 0 to 1, palette and order. A published batch owns its data or shares immutable storage through consumption. No reference into a decoder buffer may escape. |
| Lifecycle | Configure, submit batches, invalidate, clear and release. Report rejection, expired or dropped rows and source state. Bound outstanding bytes and work. A delayed callback must never restore a cleared picture. |

**Registration.** Prefer the spoke's true bearing and corrected antenna position independently. Convert a slot to degrees with `360 × slot / N`. Add true heading only to a bow-relative angle. Only the host may fill a missing field, using fresh time-aligned navigation with known clock alignment and a known antenna offset. Rotate the GPS-to-scanner offset once when deriving the origin from a GPS fix. Never treat COG as heading. Never assume the boat centre is the antenna. A chart echo requires a valid origin and true bearing. On loss of registration, invalidate affected chart imagery and show the reason. A clearly labelled relative head-up radar view can still use fresh bow-relative spokes.

**Common acceptance fixtures.** Use identical inputs and expected outcomes on both sides.

| Fixture | Expected outcome |
| --- | --- |
| N = 2048, true slots 0, 512, 1024, 1536, last sample at 1,000 m | North, east, south, west of the antenna respectively. A 90° vessel heading must leave these true bearings unchanged. |
| Heading 90° true, relative slot 0, no bearing, scanner 10 m forward of GPS | The computed origin lies 10 m east of GPS. The final echo lies 1,000 m east of that origin. Supplying that corrected origin directly produces the same result. |
| Two observations of a fixed buoy during a turn and translation | With valid per-spoke poses, both projected observations coincide within the declared sampling and projection tolerance. No whole-sweep rotation around the newest fix. |
| Sparse 8192-slot sweep, wrap at north, then a long gap | Cover ordinary sparse intervals. Preserve the missing sector. No interpolation across a range change, timeout or discontinuity. |
| Range drops from 2,000 to 500 m, then an old batch arrives | Old long-range echoes disappear and never move into the new scale. A second source is unaffected. |
| Heading lost without true bearings, invalid position, frozen feed or disconnect | No stale geographic picture. A relative display ends when its own echoes expire. Recovery requires fresh inputs. |

## Public behavior and resource ownership

| Operation | Required behavior |
| --- | --- |
| Configure | Validate positive dimensions, finite geometry, legend bounds and total allocation cost before accepting a generation. Expose supported limits and a reason for rejection. Reconfiguration is atomic. |
| Submit | Accept immutable batches through a bounded queue. Validate slot bounds, finite positive ranges, coordinates, sample counts and payload lengths. Reject malformed batches before mutation. Handle out-of-order updates without reverting a newer observation. |
| Update style | Change visibility, opacity, palette or order independently of data. Disabled sources request no repeated frames. Recolour existing indices without decoding a sweep. |
| Invalidate or clear | Hide invalid data by the next presented frame. Clear queued work and retained rows for that generation. Make repeated clears safe even before attachment or during shutdown. |
| Inspect | Return per-source age, active generation, last valid sweep, rejected batches, drops, gaps, expired rows, retained bytes and upload statistics. Coalesce status changes via existing events. Avoid one event or scheduler job per spoke. |

Follow the [threading contract](../facade/threading.md). Keep creation, configuration, presentation, detach and destruction on the owner thread. Allow a live producer to submit without waiting for the GPU. Coalesce pending updates by generation and angular row, retaining distinct observations needed during turns. Drop obsolete work under pressure and expose counters. Bound total memory across sources, including staging buffers. Wake the host on new work and use the next frame deadline for expiry even when no packets arrive. Stop producers before shutdown and reject submissions after shutdown begins.

## Rendering decisions

1. **Preserve geometry.** Derive a radial bin's distance from its actual payload length and range. For a uniformly sampled spoke with at least two bins, map the first to zero and the last to the supplied range. Reject unusable inputs. Compute ground positions from the observed antenna origin and true bearing. Reuse the chart's geographic projection, longitude wrapping, viewport offset, rotation, zoom, tilt and framebuffer scaling. Keep `GeoPosition` latitude-first and `GeoPoint` longitude-first conversions explicit.
2. **Handle motion.** A single flat disc centred on the latest position loses registration during a turn. Evaluate per-spoke sector geometry with per-row origin and bearing, or an equivalent compensated representation. Compare against independent geodesic reference points. For tilted views place echoes on the chart water plane, clip to the chart viewport and avoid draping them over relief. Suppress unsupported geometry and expose its status.
3. **Retain the legend.** Start with an indexed `VK_FORMAT_R8_UINT` image or equivalent compact storage plus a palette lookup. Use exact category sampling. Blending Doppler, trail and intensity indices as numbers creates false classifications. Bound sparse sector width by observed cadence and adjacency. Never stretch a single row across a dropout.
4. **Upload incrementally.** Batch dirty rows and pose metadata, split at wrap, reuse fenced per-frame staging space and handle device image limits on Pi. Avoid whole-sweep CPU conversion, readback, per-spoke draws, chart tile invalidation and device-wide waits in the update path. Rebuild device resources after reattachment using only still-valid data.
5. **Compose predictably.** Place radar above chart imagery and weather shading, below critical chart labels, ownship, routes, tracked symbols, alerts and host controls. Preserve [host Vulkan composition](../facade/vulkan-integration.md). Respect per-source opacity in day, dusk and night. Raw echoes must not intercept picks. Check independently controlled dual ranges, clipping, snapshot visibility and hidden-layer behavior.

## Evidence required from the implementation

- Test all shared fixtures with a deterministic clock. For synthetic bin centres compare the projected centre with the reference chart point within one framebuffer pixel, allowing separately documented input quantization. Include 0°, 90° and arbitrary chart rotations, heading-up and course-up cameras, tilt, a nonzero split viewport, high DPI, high latitudes and the antimeridian.
- Exercise invalid sizes, overflow, duplicate and delayed batches, repeated attach/detach, resize, queue exhaustion, stop during upload and a producer outliving a rejected generation. Verify no allocation growth across repeated range switches. Check that chart queries, navigation and routes work unchanged with radar off.
- Provide a headless fixture test, a full SDK consumer and deterministic [render captures](../facade/rendering.md). Verify camera-only, full engine, installed SDK and viewer builds. Run applicable Debian amd64/arm64 and Windows x64 checks. Identify missing GPU coverage explicitly.
- Compare the same chart and camera path with radar disabled, one 2048 × 1024 source at 24 rpm, two sources and an 8192-slot sparse feed. Record p50/p95 frame time, receive-to-present latency, CPU, memory, uploaded bytes and drops after warm-up and during a sustained run. Prioritize Pi 4 and Pi 5 at 800 × 480. Report measured budgets before choosing optimizations. No continuous redraw or texture allocation with radar unused.

## Implementation sequence

Agree on the public types and fixtures with the front end first. Then prove registration with synthetic sweeps, integrate rendering and publish a tested SDK revision. The front end can test discovery and protocol decoding independently. End-to-end acceptance requires its full-rendering build and the same fixture results in both projects.

## Prompt for a future implementation PR

Use this prompt only when implementation is requested.

```text
Work in bareboat-necessities/bbn-chartplotter on a new implementation branch based on current main. Read docs/radar/README.md from this planning PR and the paired front-end specification first. Inspect current facade headers, SDK examples, rendering, projection, tests and pending work. Preserve unrelated changes. Reconcile any contract drift with the companion project before publishing an API.

Implement the host-fed radar facade and Vulkan chart overlay described here. Keep the engine independent of radar protocols, sockets, boat controls and tracking logic. Deliver a public SDK example that feeds deterministic synthetic sweeps, including the shared fixtures. Implement validation, bounded ownership, incremental updates, expiry, diagnostics, camera transforms and lifecycle handling. Preserve camera-only builds and offline chart viewing.

Run the relevant unit, SDK, integration, visual and regression tests. Document usage and show measured costs with radar off and on. Separate real hardware results from emulation and state what could not be tested. Open a separate implementation PR linked to both plans and issue #300. Include the engine revision and public contract the front end should consume. Leave it open for review.
```

## References

- [Signal K Radar API and spoke definitions](https://github.com/SignalK/signalk-server/blob/master/docs/develop/rest-api/radar_api.md)
- [Mayara spoke normalization](https://github.com/MarineYachtRadar/mayara-server/blob/main/src/lib/radar/spoke.rs) and [antenna correction](https://github.com/MarineYachtRadar/mayara-server/blob/main/src/lib/radar/mod.rs)
- [OpenCPN Mayara client](https://github.com/opencpn-radar-pi/mayara_pi) for comparison of observed behavior
