# BBN Chartplotter · Route editor, automatic planning and live guidance

[Implementation prompt](PROMPT.md) · [Screen references and OpenBridge icons](README.md)

Design proposal · 28 December 2026 · [BBN main at 7316460](https://github.com/bareboat-necessities/bbn-chartplotter/commit/7316460bf1ccd41a3d587158057de705e5d8d5ec) · [OpenCPN master at 107c4b2](https://github.com/OpenCPN/OpenCPN/commit/107c4b2837bfc4c02f82d56bc72647d1d9bf981b)

## The experience

A skipper measures a shortcut across a bay. **Make route** copies the ruler points. **Check** marks where the straight leg hits an island. **Auto route** proposes a passage around it. The skipper drags a generated turn toward a preferred channel, pinning it as a required via point. A new calculation keeps that point. **Use route** accepts the proposal into the draft. **Start guidance** is a separate action with its own checks. Underway, the chart shows deviation, the next waypoint and the destination ETA together.

The same flow starts from **Routes → New**, two chart positions, saved waypoints or a fresh ownship fix. A manual route can be edited and saved offline even when a vessel profile or adequate chart evidence is missing. The plotter always distinguishes draft, checking, checked for the displayed inputs, blocked, incomplete data and expired.

## What already works

| Area | Evidence in BBN | Design consequence |
| --- | --- | --- |
| Ruler | [MeasureTool](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/ui/measure_tool.hpp#L21-L88) and [automatic placement](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/ui/measure_tool.cpp#L259-L286) | Reuse its 48 logical pixel grips, 54 pixel stems, projection and leg readouts. Only the ruler may create free points on open or replace offscreen geometry. |
| Editor | [RouteEditor](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/routing/planning.cpp#L12-L73) | Keep insert, erase, reverse, split, join and 64 undo steps. Support undo and redo across names, point identities and roles together with coordinates. |
| Viewer | [RoutePlanner](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/app/route_planner.hpp) and [touch menu](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/ui/viewer_ui.cpp#L450-L478) | Move route interaction and drawing into the route UI. Preserve existing shortcuts, profile selection, GPX snapshots and the saved “viewer” route. Replace cycling commands with direct choices. |
| Routing | [Search](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/routing/search.cpp#L564-L745) and [validation](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/routing/validation.cpp) | Use the existing offline graph search and independent vessel corridor checks. Keep all hazard decisions in the engine. |
| Navigation | [Fix and snapshot](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/facade/include/bbn/chart/navigation.hpp) and [monitor and guidance](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/routing/storage.cpp#L569-L715) | BBN already computes VMG, XTE, waypoint time and a route ETA. Two calls read fixes separately and use different deviation approximations. Unify the calculation inside the engine. |

### OpenCPN ideas worth adapting

- [Shared measurement and route leg display](https://github.com/OpenCPN/OpenCPN/blob/107c4b2837bfc4c02f82d56bc72647d1d9bf981b/gui/src/chcanv.cpp#L11758-L11805), [nearby mark reuse](https://github.com/OpenCPN/OpenCPN/blob/107c4b2837bfc4c02f82d56bc72647d1d9bf981b/gui/src/chcanv.cpp#L9344-L9373) and [touch selection after panning](https://github.com/OpenCPN/OpenCPN/blob/107c4b2837bfc4c02f82d56bc72647d1d9bf981b/gui/src/chcanv.cpp#L9639-L9725). Show one offset handle and offer a nearby mark without silently snapping.
- [Leg and waypoint actions](https://github.com/OpenCPN/OpenCPN/blob/107c4b2837bfc4c02f82d56bc72647d1d9bf981b/gui/src/canvas_menu.cpp#L755-L781) and [per-leg speed and departure time](https://github.com/OpenCPN/OpenCPN/blob/107c4b2837bfc4c02f82d56bc72647d1d9bf981b/gui/src/route_prop_dlg_impl.cpp#L334-L425). Put the common actions under the thumb.
- [Active console](https://github.com/OpenCPN/OpenCPN/blob/107c4b2837bfc4c02f82d56bc72647d1d9bf981b/gui/src/concanv.cpp#L248-L412) cycles between leg and route views. It projects SOG toward the next point for VMG and uses current SOG for the route total. [Progress logic](https://github.com/OpenCPN/OpenCPN/blob/107c4b2837bfc4c02f82d56bc72647d1d9bf981b/gui/src/routeman_gui.cpp#L86-L251) considers distance to the perpendicular arrival line and can advance after moving away. BBN should retain XTE on screen, account for later legs individually and require stronger arrival evidence.

## 1 · Chart interactions

| Gesture or action | Result |
| --- | --- |
| Tap the ruler, then Make route | Copy the exact positions in order. Keep the temporary measurement separate. Preserve the ruler shortcut M. |
| Tap a position in Add mode | Append on release. Show the bearing, leg distance, running total and estimated duration if speed is available. Offer Add at crosshair for precision. |
| Drag empty water or pinch | Pan or zoom without creating a waypoint. A captured handle owns its gesture. Cancel an interrupted drag on focus loss, rotation or a conflicting gesture. |
| Tap a waypoint | Reveal one offset grip and a sheet with name, coordinates, symbol, arrival policy, pin, save as mark and remove. Drag previews only adjacent legs. Release makes one undoable edit. |
| Tap a leg | Show bearing, distance, time, clearance and issues where available. Offer Insert here, Reroute leg and Split. A selected leg gets one large insertion handle. |
| Tap where two points overlap | Offer a short list ordered by route sequence. A scrollable point list supports precise coordinate entry, reorder, reverse, append and join. |
| Tap a saved mark | Copy its location and name into a route by default. Removing a route point leaves the independent mark intact. Any shared edit needs an explicit scope. |

At **800×480** use a compact horizontal toolbar above existing chart controls. At **360×640** use a collapsible bottom sheet with up to four primary actions. Keep targets at least 48 logical pixels, reserve the man-overboard control and respect attribution, chart piano, crosshair and status bar. Support day, dusk, night, high DPI, rotated and tilted charts. Use native translated labels, directional text isolation and shapes or line styles alongside color.

Use the [OpenBridge SVGs and control mappings](README.md#openbridge-svg-icons) for route, waypoint, GPX, check and monitoring actions. Extend the existing embedded set from `@oicl/openbridge-webcomponents@1.0.0`, maintain attribution and keep the renderer native. Preserve text labels and test all three palettes at each display scale.

A draft holds stable point IDs, names, roles, coordinates and optional mark provenance. Distinguish required start, via and finish from generated bends and from temporary geometry used to draw curves. A moved bend becomes a required via. Keep the ruler's 32-point limit independent of the editor's 2,048 points and the router's 32 intermediate required points. Explain the applicable limit before calculation and never discard points silently.

Persist named drafts and waypoint metadata in the user's [navigation.sqlite](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/routing/storage.cpp#L46-L75) through the facade. Add list, rename, duplicate and delete. Support unfinished drafts, transactional updates and old saves. Extend [GPX](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/routing/gpx.cpp) for waypoint names and standalone marks. Treat imported geometry and restored assessments as needing fresh checks.

## 2 · Automatic routing and review

1. **Check** calls `validatePassage` on the exact draft and its constraints. **Auto route** sends `calculate` the fixed endpoints and ordered pins. A leg repair preserves the rest of the draft, then checks the complete joined passage and its turns.
2. Show the selected vessel from setup or saved profiles. Confirm length, beam, draft, air draft, keel, overhead and lateral margins, turn radius and applicable uncertainty allowances. Blank fields must remain unconfirmed. Require valid water levels, currents, times and opening confirmations wherever the selected policy needs them.
3. Read local indexed vector features and mounted packs through the facade. Keep network acquisition explicit. Check for land, rocks, wrecks, shoals, restricted water, inadequate width, overhead lines and bridges, gates and locks. Respect gaps, survey quality, datum compatibility, turn geometry and coverage exclusions. A drawn sounding or a visible OSEA contour cannot establish continuous depth under the [existing evidence rules](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/src/routing/validation.cpp#L831-L849).
4. Request **one balanced result first**. The current viewer requests three immediately. A single result enables the engine's direct return and regional search paths on eligible requests. Make more alternatives available on demand. Compare distance, turns, duration, minimum clearances, sources and assumptions. Keep the selected result visually prominent.
5. Keep the chart interactive. Cancel obsolete work and reject late results using draft, profile, chart and forecast revisions. Use `hasValidatedRoute()` and fresh validity checks. Render the checked turn path, with its corridor visually distinct from the centerline. Keep the underlying draft recoverable.
6. On failure preserve both endpoints and every pinned point. Show the reason, affected leg, reported position and required versus available clearance where supplied. Offer **Show issue**, **Move point**, **Chart data** or **Change vessel** as appropriate. Distinguish a detected obstacle, missing evidence and exhausted search. Never label an unchecked fallback as verified.

Route checking is planning support for charted constraints. Require human review. Changing a route in progress creates a separate draft. Rejoin or recalculate from a fresh fix, preserve unfinished stops, recheck the remaining path and request explicit acceptance. Keep vessel traffic prediction and steering commands outside this design.

## 3 · Live navigation state

Keep `NavigationState` as the host's input. Add a proposed read-only `NavigationSnapshot::route` containing an optional `RouteNavigationState`. Attach it to an explicitly activated, immutable route revision and a specific leg. Expose start, suspend, resume, confirm-next-leg and stop via the public facade. Make the output available to a headless host without SDL, screen refreshes or protocol parsing.

Compute one result for each accepted fix, identified by fix time, sequence, route ID, revision, leg and calculation time. Process freshness expiry, holds and forecast deadlines even if no new fix arrives. Do expensive validation asynchronously. Publish or read only matching revisions. Existing `guidance()` and `monitor()` should use the same underlying projection, timing and validity logic. Keep optional fields and explicit reasons for missing data.

| Output | Definition and display |
| --- | --- |
| Active target | Stable point ID, name, active leg, next required stop and route progress. Keep generated maneuvers distinct from destinations. |
| BRG, DTW, DTK | True bearing and geodesic range to the waypoint, plus local desired track along the path. Offer magnetic display only with valid variation. Show course error as the signed shortest angle from COG to DTK. |
| XTE and along-track distance | Use a common WGS84 projection on the active path. Positive XTE means the boat is starboard of the directed track, negative means port. Label the boat's side explicitly. Report along-track station, distance to the arrival line and remaining path length separately from direct range. |
| VMG and progress speed | Waypoint VMG = SOG × cos(COG true − BRG true). Along-track speed = SOG × cos(COG true − DTK true). Convert degrees before evaluating cosine. Preserve negatives. Wind VMG requires independent wind inputs and a different label. |
| Next waypoint TTG and ETA | For a straight leg with reliable positive closing speed use DTW / waypoint VMG. Expose raw VMG and a separately labeled, time-smoothed ETA estimate. Use the fix timestamp as the time origin. Show “No closing speed” when appropriate. |
| Destination TTG and ETA | Combine the active leg estimate with remaining leg-specific times, applicable current effects, unserved holds and transit delays exactly once. Show planned arrival, live estimate and schedule difference. Use per-leg planned times when future progress is unknown and label the source. If neither is available, leave the destination ETA unavailable. Preserve the more conservative time used to check forecast and operational windows. |
| Upcoming maneuver | Show distance and time to turn, turn direction and next course only when supported by the validated path. Also expose limiting UKC, overhead clearance, pending operations and time-window risk where known. |
| Data quality | Show position age, accuracy, validity, speed source and reason for any unavailable estimate. Compute in UTC and display UTC or local time with date rollover and zone. |

**Timing test for the engine.** At 12:00 UTC a vessel has 1 NM to the waypoint, SOG 6 kn and COG 60° off its bearing. VMG is 3 kn. The waypoint ETA is 12:20. The next 5 NM at 5 kn and a remaining 10-minute hold give a destination ETA of **13:30 UTC**. Remaining distance divided by current SOG alone would give 13:00. At 90° off the bearing, suppress the live ETA. At 120°, show −3 kn and retain the separately labeled planned schedule.

### Tracking and failure behavior

- Project only onto the active segment and its permitted transition. Prevent jumps at loops, parallel legs and crossings. Preserve raw before-start and past-end status. Treat duplicate points and undefined bearings explicitly.
- Keep operator XTE warning limits, fix uncertainty, arrival radius and the swept vessel footprint distinct. If a wider permitted offset is offered, validate the enlarged swept area first. Never derive allowable deviation by consuming hull width or uncertainty reserves. Use hysteresis for alerts without delaying an invalid-state indication.
- Use an arrival circle or a forward perpendicular crossing inside a bounded gate, with a fresh accurate fix and consistent approach. Require explicit advancement by default. Offer automatic progression only as an opt-in for eligible pass-through points. A required stop, lock, wait, missed waypoint or degraded fix requires review.
- For a curved turn, expose a validated, ordered centerline with arc distances and tangent transitions. Keep hull extensions out of progress calculations. Until tracking is tested, preserve BBN's existing rejection of unsupported turns. Never guide toward the theoretical intersection of two legs.
- If position expires, clear live derivatives and pause advancement. With position but no usable velocity, retain geometric fields and suppress speed-based predictions. Reject out-of-order samples. Reset filters across gaps, route changes and leg transitions. Show cross-track deviation as diagnostic information even when guidance is suspended, if the fix remains trustworthy.
- Publish snapshot changes and distinct arrival, missed waypoint, off-track, validity, fix and completion events through the existing event bus. Transition events should fire once per transition. Keep callbacks outside locks. A new fix must never start a graph search by itself.

### Console layout

Keep signed XTE with a centered deviation scale, active point, bearing, distance, VMG and both arrival times visible on the chart. A tap expands the route summary with distance remaining, percent complete, upcoming maneuver, ETA source, actual versus planned timing and limiting conditions. On a narrow display keep the deviation scale above two short rows. If the live ETA disappears, retain the planned time with its label. The host supplies navigation data through the C++ API. Keep NMEA, Signal K, GPSD, AIS ingestion and autopilot output in the external application.

## 4 · Implementation boundaries and review order

| Proposed change | Scope | Acceptance test |
| --- | --- | --- |
| 1. Shared touch editing | Extract grip layout, hit testing and preview drawing into `src/ui/route/`. Add a route controller and common commands. Leave viewer files as adapters and keep the ruler available in builds without chart queries. | Convert a ruler, pan away and return, drag once and undo once. Pinch never adds a point. |
| 2. Waypoints and drafts | Add the point sheet, list and route library under `src/ui/route/`. Extend the facade editor, user storage and GPX in `src/routing/`. | Round-trip names and ordered pins across restart. Verify old saves, GPX, duplicate names, split, join, reverse, deletion and undo. |
| 3. Automatic planning | Move viewer planning UI into `src/ui/route/`. Connect Check, Auto route, alternatives, issues and cancellation to the routing facade. | Exercise island, wreck, shoal, bridge, gap and OSEA-only cases. Verify stale results cannot replace a newer draft. |
| 4. Route navigation state | Add the headless tracker in `src/navigation/`, public output and actions in `src/facade/`, and shared validity and timing logic with `src/routing/`. | Replay deterministic fixes with positive and negative XTE, 359° wrap, stalled and reverse motion, stale fixes, loops, high latitudes, antimeridian, waits, expired conditions and unsupported turns. |
| 5. Underway console | Add the compact and expanded console, deviation scale, alerts and recovery actions in `src/ui/route/`. Use only public facade data. | Console and headless snapshot agree for identical inputs. Replay loss and restoration, missed gates and a canceled reroute. Verify no silent route or leg switch. |

Run existing measure, navigation state, navigation query and facade boundary tests. Add real SDL touch-event sequences, pointer cancellation, multi-touch, accessibility and translated text checks. Capture 800×480 and 360×640 in all palettes. Test desktop Linux and Windows plus Linux arm64. On Pi 4 and 5 measure drag latency, redraw cost, memory, cancellation time and time to the first proposal using offline packs. Verify no per-frame SQLite scans or blocking waits. These are proposed tests, with no hardware performance claim.

### References for review

[BBN routing limitations](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/docs/routing/limitations.md) · [BBN route validity](https://github.com/bareboat-necessities/bbn-chartplotter/blob/7316460bf1ccd41a3d587158057de705e5d8d5ec/docs/routing/route-validation.md) · [OpenCPN route creation](https://opencpn.org/wiki/dokuwiki/doku.php?id=opencpn%3Amanual_basic%3Acreate_routes) · [UK MCA guidance on electronic navigation, sections 5.9.3–5.9.4](https://www.gov.uk/government/publications/mgn-379-mf-amendment-1-use-of-electronic-navigational-aids/mgn-379-mf-amendment-1-use-of-electronic-navigational-aids)
