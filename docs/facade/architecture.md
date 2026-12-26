# Chart engine architecture

The host owns Engine, the event loop and any visible window. An engine owns one scene. Actions, Layers and Rendering are views of that scene and expire when their engine is destroyed. Retain callback subscriptions separately. Store IDs and value snapshots across updates. The application can destroy a subscription after the scene is gone.

A data-only engine starts without a display connection. It can apply options, submit work, position the camera, transform coordinates, compute bounds and dispatch events. The lightweight build with BBN_BUILD_CHARTPLOTTER switched off omits the PROJ measurement module and the graphics adapters. In a full build, a host can link the SDL or Vulkan adapter without linking the viewer UI.

A graphics attachment owns its device and chart session. The session coordinates chart selection, the resident cache, activation, basemap and terrain preparation using the existing resource manager and preparation workers. Each viewport request includes the current quilt. The loader can discard superseded work. The owner thread consumes updates and applies retirements and the activation plan before drawing. Terrain retains shared references to the source charts it needs. Changing camera parameters does not copy chart geometry.

The renderer records the chart using a viewport and scissor inside its framebuffer. Optional host commands can use the rest of that framebuffer. The host controls presentation frequency. No image is copied to the CPU unless the host requests a capture or snapshot.

Keep session state separate across engine instances. Device resources belong to their attachment. Disk cache files, installed packs, the SDL video subsystem and third-party process settings can be shared. Use distinct cache roots when independent disk state matters.

## Integration during migration

The reference viewer currently uses the same camera commands, render surface, residency updates, chart activation code and chart runtime. The viewer still orchestrates frame readiness and terrain traces, uses native handles to supply its UI and inspect the rendered scene, and runs its own navigation, hydrographic and pack controls. These are private migration dependencies. An external host using the documented adapters does not need the reference UI or its main loop.
