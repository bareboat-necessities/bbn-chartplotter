# Chart indicators

Use Shift+L and Apply or press Ctrl+U (units) and Ctrl+O (overzoom). Both start enabled each session. Plain U still changes vector portrayal. Known depth units appear in translucent raised lettering beneath the navigation controls. Mixed or unknown units retain an amber warning badge. Raster labels stay in their printed units. Unknown KAP units remain unknown. The units warning considers the active chart stack, so a covered sheet may also contribute.

Scale compares the center chart with the horizontal ground resolution at the center using the standard 0.28 mm display pixel. A tilde marks nominal or raster scale. Above 2× a magnifier and scale factor appear. At 4× an amber triangle marks OVERZOOM. At 10× a red triangle marks EXTREME OVERZOOM. Warnings clear 3% below each threshold. Magnification adds no survey detail. Indicators hide during menu interaction, chartless views and batch exports.

Press N or tap the compass to cycle north, course, heading and manual. NO COURSE or NO HEADING means the view is holding its angle because the source is unavailable. Course requires at least 0.5 m/s. R resets the view. Ctrl+N hides the compass without changing the mode. Space toggles follow. Panning suspends it. A small target beside the compass indicates follow is armed. Shift+L also controls the outline, look-ahead (30 seconds by default), heading, accuracy, six-minute course line and ownship.

Ctrl+I toggles the fix indicator. Tap it for position details. OFA small target beside the compass indicates no position, LOST an invalid fix, OLD an expired fix, LOW degraded quality, FIX a recent position and DGN enhanced quality. A retained lost or stale position appears gray. An external application must supply vessel state.

GPS, orientation, follow, magnification and overzoom use [OpenBridge SVG icons](../src/third_party/openbridge/OpenBridge-NOTICE.md) bundled with the viewer. The compass needle rotates independently of the mode symbol.
