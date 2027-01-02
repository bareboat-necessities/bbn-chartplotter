# Host UI and examples

The rendering adapter borrows the host window. The engine owns the Vulkan surface, device, swapchain and submission sequence. Set a logical viewport for the chart and reserve room for controls. Forward only unconsumed gestures to Actions. Keep application data in your own model. Feed position samples and overlay batches directly to the engine. No navigation transport runs inside the SDK.

## Reuse the chart tools

Link `CHART_API::ChartTools` for the SDL setup wizard, chart pack manager, ruler and route overlay. Hosts can use the installed SDK without the viewer executable or its source tree. The setup profile uses nlohmann JSON. The interactive route layer requires chart queries. Include only the controls you use from `<chart_api/chart/tools/…>`.

| Header | What the host supplies |
| --- | --- |
| `wizard.hpp` | A profile, a job request, command-line overrides and the step returned by `setup::initialStep`. A negative step skips setup. Pass a `setup::PageFactory` to `setup::wizard` for two extra pages, review tiles and validation. Run the wizard before opening the main SDL window. |
| `pack_manager.hpp` | A callback to `engine.storage().processPacks`, the agreement, a camera view and a canvas. Call `tick()` while the manager has pending work. `showUpdates()` opens the installed charts and looks for newer ones. `showImport()` opens the choice of folders. Call `setOffline()` when you change the engine's network mode. |
| `measure_tool.hpp` | Logical chart coordinates, a button rectangle and a camera. Enable `Frame::routes` only if the host handles `takeRoute()`. Distances follow `setDistanceUnit()` from `distance.hpp`, as they do in the object search. |
| `route_overlay.hpp` | A route draft, selection and validation result. Use `RouteOverlay` for chart geometry, projected waypoints, leg hit testing and grips. The host owns the edit session and dialogs. |

The types above are exposed in `chart_api::chart`. The [front end](https://github.com/bareboat-necessities/bbn-chartplotter-front-end) implements `WizardPages` for boat and GPS antenna settings and uses the same chart installation pages as the viewer. The engine computes progress from visible steps. Applications should store checkpoint identifiers unchanged.

## Custom UI

Build examples/custom-ui with the installed SDK. Pass a local chart path as its first argument or run it with the offline basemap. The toolbar controls zoom, orientation and layer visibility. The demo supplies a simulated vessel and moving target, handles chart picks and uses subscriptions to update status. Set CHART_API_DEMO_FRAMES to a positive number for a bounded rendering smoke test.

For the optional [UI Widgets Depot](https://github.com/bareboat-necessities/ui-widgets-depot) backend, configure the sample with `-DCHART_API_WITH_UWD=ON -DCHART_API_UWD_SOURCE_DIR=/path/to/ui-widgets-depot`. An installed uwd CMake package also works if it supplies uwd::vulkan. The sample prepares resources outside the chart pass, draws host controls in the existing subpass and releases resources while the device is idle. Keep the context alive through release. See [Vulkan composition](vulkan-integration.md).

## Example index

| Directory | What to try |
| --- | --- |
| minimal-viewer | Open a local chart and pan with the mouse. |
| navigation-feed | Submit a timestamped vessel fix with dimensions and heading. |
| chart-events | Observe a view change triggered by a startup callback. |
| custom-overlays | Add a route, update its group and remove it. |
| moving-targets | Batch position updates. |
| chart-inspector | Supply a prepared feature database and a name. |
| layer-controls | Discover providers and compare requested and effective layers. |
| [weather-sample](../../examples/weather-sample/main.cpp) | Sample a local GRIB forecast at a latitude and longitude. |
| offline-packs | Inspect installed revisions with networking disabled. |
| headless-query | Supply a database path, latitude and longitude. |
| [object-search](../../examples/object-search/main.cpp) | Find lights near a position and inspect their source records in local charts and vector packs. |
| offscreen-render | Capture chart.png using a hidden SDL surface. |
| custom-ui | Combine navigation, action buttons, picking and overlays. |

## Routing examples

Build these examples with chart queries enabled. They use the same headless engine as the viewer.

| Example | Task |
| --- | --- |
| [headless-routing](../../examples/headless-routing/main.cpp) and [automatic-routing](../../examples/automatic-routing/main.cpp) | Calculate a passage using the public API |
| [routing-with-sqlite](../../examples/routing-with-sqlite/main.cpp) and [routing-with-prepared-packs](../../examples/routing-with-prepared-packs/main.cpp) | Select a local feature database or installed charts |
| [route-validation](../../examples/route-validation/main.cpp) and [route-alternatives](../../examples/route-alternatives/main.cpp) | Check an itinerary or request alternatives |
| [bridge-aware-routing](../../examples/bridge-aware-routing/main.cpp) and [tide-aware-routing](../../examples/tide-aware-routing/main.cpp) | Supply air draft or water-level conditions |

## Reference panel integration

For the desktop workflow use chart_api/chart/adapters/session.hpp. Create a SessionPlan from validated settings. Use its home, saved view and window settings to initialize the camera. Call open once with the matching engine and a Vulkan SDL window. It returns a MapSession. The session drives that attachment instead of a separate renderFrame loop. Assign PanelHost callbacks individually for custom controls. Default callbacks leave automatic quilting active and do no panel drawing.

Use waitMilliseconds to bound SDL waits. Process input, dispatch queued engine events, call beginFrame, update display settings and advance, then present as needed. A true present result ends a finite capture sequence. Panel arguments are borrowed for the synchronous call. The quilt callback must return a non-null stable snapshot. Retain any returned centerChart pointer through status construction. Keep panel objects alive during calls, close the session, destroy inspectors and the session, then shut down the engine and destroy the window. For a new MFD the minimal-viewer loop is the smaller starting point.
