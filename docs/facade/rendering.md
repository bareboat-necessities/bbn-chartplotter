# Host rendering

Link CHART_API::ChartEngineSDL and include `<chart_api/chart/adapters/sdl.hpp>`. Initialize SDL video, create an SDL_WINDOW_VULKAN window, then attach it with `engine.rendering().attach(chart_api::chart::sdl::windowTarget(window))`. The host owns both SDL and the window. Attach, update, present, detach and destroy on the thread that owns the engine and window.

Start the engine once. Install a wake-up callback before startup, for example one that pushes a registered SDL event. At each wake or input event, dispatch events, call update, then renderFrame if needsFrame returns true. Check each Result. A successful false presentation can occur while a window is minimized or its swapchain changes. A visible host should request a frame after exposure. Use nextDeadline to schedule animation or view settling. The initial update starts selection and preparation, so a successful first frame can still show just coastline. ChartReady, ChartFailed and chartStack report subsequent changes.

Embedded charts and the viewer use the same automatic regional providers, including imported CM93 charts, and the same cached coverage outlines at world and maximum detail scales. The engine reads the [configured cache and installed packs](storage.md) in the background and wakes the host when outlines change. Hiding nautical charts also hides these outlines.

Use setViewport with a top-left origin in logical pixels after attachment. The camera projection includes this offset. Pass PixelSpace::framebuffer for physical pixel coordinates. The chart plane uses Web Mercator, a positive clockwise rotation in degrees, and tilt measured from overhead. View.center uses projected metres. Use centerOn and screenToGeo for geographic positions. metersPerPixel reports ground distance at the center, and setScale takes a scale denominator. For an embedded viewport, compose controls outside the chart in the same render pass. The pass clears the whole target.

Capture renders synchronously and returns the whole framebuffer as RGBA8, including host composition. Snapshot writes PNG. These explicit exports incur readback. The offscreenTarget adapter creates a hidden SDL Vulkan window, so it still requires a video backend, for example X11 with Xvfb. Data-only use has no such requirement.

Stop accepting submissions, shut down or detach, then destroy the window and quit SDL. Detach releases the device and worker-owned scene. A fresh target can then attach to the same running engine.
