# Layers and selection

Use layers().show, hide or toggle on the render thread. LayerStatus distinguishes a requested layer from its observed visibility. A layer can be requested while a parent is hidden, while no data is loaded, or while terrain is outside the active camera mode. Read after a successful frame. A reason of unsupported indicates there is no separate control for that layer.

Enable providers by Provider value. Explicit provider selection replaces automatic regional selection. chartStack returns value snapshots at the current center. A stack entry can be available but hidden or replaced. Native scale and display scale are denominators. Coverage bounds use projected metres. Use the stable chart ID for fitChart, quilt, isolate and hideChart. A manual edition choice is preserved in the quilt. restoreAutomaticSelection removes manual choices. Changes take effect at the next update.

The dispatcher keeps independent LayerChanged notifications per layer, and independent ChartReady and ChartFailed notifications per chart. Repeated updates to one key retain its newest value at the original dispatch position. Drain events each host tick. A burst beyond 256 distinct chart notifications before a drain emits RenderingLimited. Read chartStack to resynchronize after such a burst. Terminal operation notifications use separate capacity.

Hiding the raster layer suppresses activation of incoming as well as resident sheets. The center stack can still list their coverage. The worldwide shoreline has an independent visibility control and may remain visible when all nautical charts are hidden.
