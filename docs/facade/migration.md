# Migrating an application

Use CMake targets and public headers. Remove source tree include paths and renderer, database and worker ownership from the host. The reference program keeps argument parsing, SDL event handling, presentation and exit codes.

| Existing responsibility | Public replacement |
| --- | --- |
| Defaults, bounds and resource budgets | Options::defaults, validate, preview and apply |
| Window startup and scheduling | SDL windowTarget, Rendering, nextDeadline and Events::setWakeupCallback |
| View manipulation and measurement | Actions, measure, destination and measureLeg |
| Layer menu and chart piano | Layers and ChartStackEntry, or MapSession panel snapshots for the reference controls |
| Portrayal and status | EngineOptions, LayerStatus, rendering statistics and UiFrame |
| Overlay demo, vessel and tracks | Navigation, Overlays and OverlayBatch |
| Chart object search | objectKinds, Queries::findObjectsAsync and Queries::feature |
| Forecast display and time selection | Weather, Layer::weather and Actions::fitWeather |
| Pointer inspection | Queries::pick or Inspector with the current Presentation |
| Desktop station and context panels | Environment observers, Queries and Navigation::context |
| Passage planning and guidance | Routing for profiles, drafts, validation and guidance, NavigationSnapshot::route for tracking |
| Preparation and maintenance | Storage::run and Storage::submit |
| Pack management | Storage::packs with PackRequest and PackReport |
| Image and vector output | Rendering::snapshot, Rendering::capture and exportPdf |

The terminal pack entry point retains consent prompts and command output for scripts. A graphical application can use the typed request and report directly. Check [prepared pack compatibility](../packs.md#pack-compatibility) separately from writable cache compatibility. Retain provider attribution, license requirements and the distinction between modeled terrain and navigational evidence.

Public API revision 1 is experimental. Pin matching headers, libraries and resources. The project does not promise binary compatibility between compilers or revisions. Recompile consumers on upgrade and check capabilities and optional CMake targets.
