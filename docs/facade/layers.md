# Layers and selection

Use layers().show, hide or toggle on the render thread. LayerStatus distinguishes a requested layer from its observed visibility. A layer can be requested while a parent is hidden, while no data is loaded, or while terrain is outside the active camera mode. Read after a successful frame. A reason of unsupported indicates there is no separate control for that layer.

Enable providers by Provider value. Explicit provider selection replaces automatic regional selection. chartStack returns value snapshots at the current center. A stack entry can be available but hidden or replaced. Native scale and display scale are denominators. Coverage bounds use projected metres. Use the stable chart ID for fitChart, quilt, isolate and hideChart. A manual edition choice is preserved in the quilt. restoreAutomaticSelection removes manual choices. Changes take effect at the next update.

selection returns the manual choices in force: the chart on top, whether it is isolated, and the hidden charts. Show it wherever the chart is shown, because a hidden or isolated chart leaves others out. hidden lists charts of any place, while chartStack marks only those at the center. The chart on top ends by itself once the center of the view leaves that chart. Read selection after ChartStackChanged to notice that. showChart ends hideChart for one chart and keeps every other choice. Call both on the render thread.

painted returns the charts selected for the whole view in paint order, bottom first, with the charts that are still pending. Use it for facts about everything in view, such as attributions and printed depth units. Two sheets with different units can share the view while chartStack lists only the one at the center. rasterDepthUnits is unset for a vector chart, whose depths follow the display unit. An empty string means that the sheet does not state its unit. Read it after ActiveChartsChanged, ChartStackChanged or LayerChanged. It is empty while no target is attached or the nautical charts are hidden. In the world overview its charts are drawn as outlines only.

The dispatcher keeps independent LayerChanged notifications per layer, and independent ChartReady and ChartFailed notifications per chart. Repeated updates to one key retain its newest value at the original dispatch position. Drain events each host tick. A burst beyond 256 distinct chart notifications before a drain emits RenderingLimited. Read chartStack to resynchronize after such a burst. Terminal operation notifications use separate capacity.

Hiding the raster layer suppresses activation of incoming as well as resident sheets. The center stack can still list their coverage. The worldwide shoreline has an independent visibility control and may remain visible when all nautical charts are hidden.

ProviderInfo includes the source ID, producer, product and terms where published. An unavailable adapter such as EuRIS reports supported=false. The selected settings can include automatic regional providers. ChartEntry uses projected coverage bounds and includes edition, update and issue date when available. Empty text means that metadata was unavailable. expectedUpdate is the requested ENC update, which can differ from an installed revision. Raster sheets can report printed depth units. hasContourOrSoundingGeometry describes resident vector geometry only. It remains unset for raster or missing geometry. It cannot establish depth at a point. Use Queries with provenance and completeness checks for that.

## Coordinate frame

`Layer::graticuleFrame` controls the scale frame around the coordinate grid. Hiding the frame leaves grid lines visible. Hiding `Layer::graticule` suppresses both and preserves the frame preference. A requested frame then reports `VisibilityReason::parentDisabled`. The corresponding startup settings are `display.graticuleFrame` and `display.graticule`.

## Weather

`Layer::weather` controls the forecast independently of `Layer::userOverlays` and the chart providers. It starts requested, with no data until a supported file loads. Status reports forecast availability even in a data-only engine. Use `engine.weather().state().bounds` for selected coverage and `sample` for point availability. Hiding weather pauses the forecast clock. Closing the file releases cached frames. Geographic weather objects are non-pickable and projected at sea level.
