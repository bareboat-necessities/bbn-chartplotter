# Chart engine architecture

The host owns Engine, the event loop and any visible window. An engine owns one scene. Actions, Layers and Rendering are views of that scene and expire when their engine is destroyed. Retain callback subscriptions separately. Store IDs and value snapshots across updates. The application can destroy a subscription after the scene is gone.

A data-only engine starts without a display connection. It can apply options, submit work, position the camera, transform coordinates, compute bounds and dispatch events. The lightweight build with CHART_API_CAMERA_ONLY switched on omits the PROJ measurement module and the graphics adapters. In a full build, a host can link the SDL or Vulkan adapter without linking the viewer UI.

A graphics attachment owns its device and chart session. The session coordinates chart selection, the resident cache, activation, basemap and terrain preparation using the existing resource manager and preparation workers. Each viewport request includes the current quilt. The loader can discard superseded work. The owner thread consumes updates and applies retirements and the activation plan before drawing. Terrain retains shared references to the source charts it needs. Changing camera parameters does not copy chart geometry.

The renderer records the chart using a viewport and scissor inside its framebuffer. Optional host commands can use the rest of that framebuffer. The host controls presentation frequency. No image is copied to the CPU unless the host requests a capture or snapshot.

Keep session state separate across engine instances. Device resources belong to their attachment. Disk cache files, installed packs, the SDL video subsystem and third-party process settings can be shared. Use distinct cache roots when independent disk state matters.

## Reference viewer

The application maps terminal input to a JobRequest. Storage and the SDL job runner share the same validation and batch processing code. A display job produces a one-shot SessionPlan. The application creates the SDL window and supplies panel functions. MapSession owns the frame orchestration and coordinates the camera, uploads, transitions, background loading, status and capture. The standard Rendering adapter uses the same ChartRuntime, resident publication, renderer and activation implementations.

The host draws UI via Presentation and receives value types including ChartStackEntry, StackSummary and UiFrame. Inspector owns the inspection worker and presents labels and details. Environment owns optional context and station observers. No UI target needs the engine source include directory. The installed targets recreate third-party dependencies and expose only the public include directory to hosts. The boundary test also rejects relative private includes.

A few shared, framework-independent values retain their historic C++ namespace for source compatibility. Use the aliases in chart_api::chart when available. All declarations required by a consumer are installed under chart_api/chart.
