# Chart indicators

Use Shift+L and Apply or press Ctrl+U (units) and Ctrl+O (overzoom). Both start enabled each session. Press **U** without Ctrl to cycle sounding units. Known depth units appear in translucent raised lettering beneath the navigation controls. Mixed or unknown units retain an amber warning badge. Raster labels stay in their printed units. Unknown KAP units remain unknown. The units warning considers the active chart stack, so a covered sheet may also contribute.

Scale compares the center chart with the horizontal ground resolution at the center using the standard 0.28 mm display pixel. A tilde marks nominal or raster scale. Above 2× a magnifier and scale factor appear. At 4× an amber triangle marks OVERZOOM. At 10× a red triangle marks EXTREME OVERZOOM. Warnings clear 3% below each threshold. While the view pans or zooms, the factor keeps comparing with the last center chart until the chart under the new center is known. Magnification adds no survey detail. Indicators hide during menu interaction, chartless views and batch exports.

Press N or tap the compass to cycle north, course, heading and manual. NO COURSE or NO HEADING means the view is holding its angle because the source is unavailable. Course requires at least 0.5 m/s. **R** resets orientation. **Home** restores the starting view. Ctrl+N hides the compass without changing the mode. Space toggles follow. Panning suspends it. A small target beside the compass indicates follow is armed. Shift+L also controls the outline, look-ahead (30 seconds by default), heading, accuracy, six-minute course line and ownship.

Press **Ctrl+I** to toggle the fix indicator. Tap it for position details. These are the English labels for the [position supplied by the host](navigation-api.md).

| Indicator | Meaning |
| --- | --- |
| **NO GPS** | No position supplied |
| **FIX LOST** | The source reported loss of fix |
| **STALE** | The last fix has expired |
| **WEAK FIX** | Degraded quality |
| **GPS FIX** | Recent standard fix |
| **GPS+** | Differential or enhanced fix |

A retained lost or stale position appears gray.

GPS, orientation, follow, magnification and overzoom use [OpenBridge SVG icons](../src/third_party/openbridge/OpenBridge-NOTICE.md) bundled with the viewer. The compass needle rotates independently of the mode symbol.

## Coordinate grid

Latitude and longitude lines cross the chart, with a scale frame round its edge. The frame's alternating bars mark a fixed interval, which is one minute at middle zooms. **One minute of latitude is about one nautical mile.** On a north-up chart, read distances from the side scales, level with the area you are measuring. Never use a longitude scale for distance, because its minutes shrink toward the poles. On a rotated or tilted chart, use the [measuring tool](user-guide.md#measure-distance) instead.

The spacing follows the zoom, from 180° to 0.01′. Labels show degrees and decimal minutes. On a rotated chart each side of the frame shows whichever coordinate changes most along it. In a 3D view the grid lies at sea level. The grid gives way when graphics memory is too short for the chart.

The grid starts enabled. To hide it:

- Press `G`, or clear **Coordinate grid** in the Layers panel (`Shift+L`).
- Start with `--grid off`. An isolated `--layer` view also starts without it, unless you add `--grid on`.
- Export a PDF without it using `chart-pdf --pdf-grid off`.

To hide only the frame and keep the lines with their labels:

- Clear **Coordinate frame** in the Layers panel (`Shift+L`).
- Start with `--grid-frame off`.

The chart then reaches the edge of the window. The frame belongs to the grid, so it stays hidden while the grid is off.

The S-101 catalogue has scale bar symbols but no graticule, so the grid uses its own muted greys for day, dusk and night.

## Night shadow

Zoom all the way out to see where it is night. A shadow covers the side of the world turned away from the sun, for the current date and time of the computer's clock. It starts at sunset and darkens through twilight until the sun is 18° below the horizon. It moves while you watch and fades out as you zoom in, before the view shows less than half of the world.

The shadow starts enabled. To hide it, clear **Night shadow** in the Layers panel (`Shift+L`) or start with `--night-shadow off`. A snapshot, a `--frames` run and an isolated `--layer` view leave it out, unless you add `--night-shadow on`.

The shadow is not a table of sunrise and sunset. Do not use it to time an arrival.
