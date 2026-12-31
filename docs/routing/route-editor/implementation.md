# Route editor in the native viewer

These captures show the earlier SDL and Vulkan viewer on Linux. The route editor now runs in the front end. For normal use, see [Plan a route](../../user-guide.md#plan-a-route). The playback host supplies a synthetic GNSS fix, a named draft and a demonstration vessel. The routing engine reads the island fixture's SQLite feature database. This fixture has no display tiles, so the host draws its depth area and land rectangle as native chart overlays. The menu, editor, route geometry, conflict marker and console are the application UI. This fixture is for testing only.

## Plan a passage

The menu shows symbols from [OpenBridge](../../../src/third_party/openbridge/OpenBridge-NOTICE.md) in every language. Panels have a name. Switches light up when they are on and settings show their value. Holding a symbol shows its name and state without using it. The red man-overboard action stays available on the menu. On the chart the separate MOB button moves above the route panel.

| 800 × 480 · English | 360 × 640 · Spanish |
| --- | --- |
| ![Main menu](captures/menu-day.png) | ![Menú](captures/menu-es-day.png) |

| Arabic · Main menu at dusk | Arabic · Route actions at dusk |
| --- | --- |
| ![Arabic touch menu](captures/menu-ar.png) | ![Arabic route actions](captures/route-ar.png) |

Open **Routes** and tap the chart. Each tap adds a point. Dragging the chart does not place one. The last point again, **✓** or **Enter** finishes. **M** opens the ruler and **Make route** copies its points. **Saved → Island** opens the draft of the playback fixture.

![A plain leg across the island](captures/draw-day.png)
![Ruler](captures/ruler.png)

**New** starts an empty route. An unsaved route that was open goes to the library first.

The first calculation asks for the boat. The type and length are enough. Values marked **≈** are estimates that follow the length until someone enters a number.

| Length | Estimates |
| --- | --- |
| ![Number pad](captures/number-day.png) | ![Boat form](captures/chart-boat.png) |

Names use a keyboard. The value is highlighted when it opens, so the first key replaces it. A tap on it keeps the text.

![Keyboard](captures/keyboard-day.png)

On the NOAA charts of Chicago (US5CHIJM, US4IL1XY and US2GRLAB) the leg below passes too close to a wreck with 7.6 m over it. **Auto route** goes around it. The thin line is the original leg.

| Leg | Proposal for a 12 m yacht |
| --- | --- |
| ![Leg over a wreck](captures/chart-leg.png) | ![Route around the wreck](captures/chart-proposal.png) |

**Check** keeps the direct leg and marks the first land conflict. **Show issue** centers the reported position. Data gaps and exhausted search have separate outcomes.

![Blocked straight line](captures/blocked-day.png)
![Spanish conflict explanation](captures/blocked-es-day.png)

**Auto route** requests one balanced candidate. **Compare** requests alternatives. Review the source, under-keel clearance, distance and planned time before accepting.

![Proposal around the island](captures/proposal-day.png)

**Use route** accepts the proposal into the draft. Circular points are required. Diamonds are generated turns. Selecting a turn reveals the offset grip. The point itself can be dragged too. Moving it pins it and invalidates the previous assessment. **Undo** reverses one drag.

![Accepted proposal](captures/accepted-day.png)
![Selected generated turn](captures/turn.png)

**Start guidance** requires a current assessment and an eligible position. If the boat is too far from the leg, the panel shows the distance and the limit. **Save** is independent. Navigation tracks an immutable revision. A new calculation or edit cannot replace the active route. Rejoin creates a separate draft from a fresh fix through remaining stops. Review and accept the replacement, stop the old guidance, then start the new revision.

## Underway

| Palette | 800 × 480 | 360 × 640 |
| --- | --- | --- |
| Day | ![Day console](captures/landscape-day.png) | ![Day console in Spanish](captures/portrait-day.png) |
| Dusk | ![Dusk console](captures/landscape-dusk.png) | ![Dusk console in Spanish](captures/portrait-dusk.png) |
| Night | ![Night console](captures/landscape-night.png) | ![Night console in Spanish](captures/portrait-night.png) |

Tap the console for the route summary, schedule difference, track, fix accuracy and age, estimated arrival based on smoothed VMG, maneuver and limits. **Next** requires arrival evidence and any mandatory wait to be satisfied.

![Expanded summary](captures/details-day.png)

A lost fix removes live geometry and predictions from the console. The planned time remains labeled. A new trustworthy fix restores the live values.

![Fix lost](captures/loss-day.png)
![Fix restored](captures/restored-day.png)

## Reproduce the historical playback

These commands reproduce the original viewer captures at [revision 1d25fd5](https://github.com/bareboat-necessities/bbn-chartplotter/tree/1d25fd56d997c3e62dc669ebb3083b5de7e129ce). Use a checkout of that revision for this section. The current editor and guidance console run in the [front end](https://github.com/bareboat-necessities/bbn-chartplotter-front-end).

Build with SQLite, chart queries, the SDL adapter, Vulkan viewer and tests enabled. The playback program is an optional test target. Run from the repository root using a fresh temporary directory. On Linux the following commands use the active display.

```sh
cmake -S . -B build -DCHART_API_FEATURE_DATABASE=ON
cmake --build build --parallel 4
cmake --build build --target route-viewer --parallel 4
test_root=$(mktemp -d)
export XDG_DATA_HOME="$test_root/data"
build/navigation-query-tests --routing-fixture "$test_root/island" island
build/route-viewer --offline --basemap-only --no-basemap --no-relief \
  --cache-dir "$test_root/island" --touch-controls on --ui-scale 1 --msaa 1 \
  --view -.016,-.009,.016,.009 --size 800x480 --palette day --language en
```

For portrait use `--view -.017,-.030,.017,.030 --size 360x640 --language es`. For the Arabic menus use `--language ar --palette dusk`. Start the playback with `--palette day`, `--palette dusk` or `--palette night` so the synthetic water and land use the matching palette. While the host runs, creating a file named `simulate-loss` in its working directory interrupts the replay fix. Moving that file away restores it. The host writes its synthetic profile and Island draft to `replay.sqlite` in the fixture cache.

The fixture reports a stationary test position with injected course and speed. It exercises the console and loss recovery. The navigation tests separately replay movement, expiry, arrival and the 12:20 / 13:30 UTC timing case.
