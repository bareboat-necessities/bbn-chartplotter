# Weather from local GRIB files

Open **Weather** with **F4** or the touch menu. Use **Open** to browse the current directory and **Up** to visit its parent. **Path** accepts a pasted or typed path. Press Enter to open it. The chart stays in place unless you select **Fit**. Open a replacement at any time. A failed replacement leaves the previous forecast active.

Files may use .grb, .grib, .grb1, .grib1, .grb2 or .grib2, optionally compressed with gzip or bzip2. The decoder checks content. Weather has no network service. Use the viewer's offline option to keep charts offline too.

## Reading the chart

The field button cycles the supported parameters. The adjacent button selects a model run by UTC initialization time. The timeline displays valid UTC, and the lead indicates elapsed forecast hours since initialization. The initial selection is the nearest available time in the latest supported run. An explicit field at open selects the latest run providing that field. A forecast whose last frame is past is marked **Expired**. These are model predictions. Check the source, forecast age and grid resolution before using them for a passage.

| Field option | Scale and interpretation |
| --- | --- |
| wind, gusts | 10 m component wind and gust speed in knots. Wind direction is **from** degrees true. A 270° wind points east. |
| pressure | Mean sea level pressure in hPa. Turn on **Isobars** to draw labeled 4 hPa contours with any shading. |
| waves, wave-period, wave-direction | Significant combined wave height in metres, mean or primary period in seconds and mean or primary direction in degrees true, when present. |
| temperature, sea-temperature | Air at 2 m and sea surface in °C. |
| precipitation, rain-rate | Accumulated water in mm over the message interval, or a rate in mm/h. See the inventory for the interval. |
| currents | Surface model currents in knots with flow **toward** degrees true. Tidal station predictions have their own controls. |

The color legend stays fixed between frames. Use **Arrows** for wind or for current flow when currents are selected. The direction is omitted in calm conditions. Cycle **Center**, **Cursor** or **Own boat** to sample the selected field. A missing value, missing boat fix or position outside coverage shows **Unavailable**. The opacity slider runs from clear to opaque with a default of 40%. High opacity can obscure chart features.

## Playback

Drag the timeline for discrete forecast times. The transport buttons jump to the first or last frame, step, play or pause. Each step lasts one second at 1× regardless of the interval between timestamps. Tap the speed to cycle through 0.5×, 1×, 2× and 4×. **Loop** repeats the timeline. Collapse with ▼ and tap the date to expand. Minimizing or hiding the weather layer pauses playback. Navigation, AIS, tidal predictions, night shading and route timing keep their own clocks.

## Command line

Run these examples from the source tree with the built viewer on PATH.

```sh
chartplotter --grib tests/weather/gfs.grib2 --grib-info
chartplotter --offline --grib tests/weather/steps.grib1 --grib-fit --grib-time first --grib-play --grib-speed 2 --grib-loop
chartplotter --offline --grib tests/weather/gfs.grib2 --view=-145,25,-112,48 --grib-field wind --grib-opacity 0.4 --grib-arrows on --grib-isobars on
chartplotter --offline --grib tests/weather/waves.grib2 --grib-field waves --grib-time 2021-11-30T00:00:00Z --grib-fit --size 800x480 --snapshot waves.png
```

Inventory runs without a window. Use --grib-info with the path and an optional --grib-field to check availability. Select first, last or an ISO UTC timestamp. A timestamp between frames selects the nearest one, preferring the earlier frame on a tie. Snapshot capture waits for the selected field. Use a fixed time for repeatable captures. Playback and snapshot cannot be combined.

## Embedding

Use a running Engine. See the [headless SDK example](https://github.com/bareboat-necessities/bbn-chartplotter/blob/main/examples/weather-sample/main.cpp).

```cpp
using namespace chart_api::chart;
auto& w = engine.weather();
auto changed = engine.events().subscribe<WeatherChanged>(
    [&](const WeatherChanged&) { refreshControls(w.state()); });
if (auto opened = w.open("atlantic.grib2", WeatherField::wind); !opened)
    report(opened.error().message);
// After the loaded event, check state().fields and choose a field.
if (auto selected = w.setField(WeatherField::wind); selected) {
    w.setOpacity(0.4).value();
    w.setWindArrows(true);
    w.setIsobars(true);
    engine.layers().show(Layer::weather).value();
    w.setPlaybackSpeed(2).value();
    w.setLoop(true);
    w.play();
}
```

Issue controls on the engine owner thread. Opening, changing fields and seeking enqueue work. The previous complete frame and timestamp remain available during loading. The engine coalesces repeated events by change kind. Drain them with processEvents and use the normal host wakeup and draw loop. Keep the subscription alive. Use wait only from a batch or headless context. Cancel drops outstanding work, close removes the file, and shutdown joins the worker. The engine owns the service. State exposes a diagnostic for failed requests, a warning if optional products cannot be decoded, and resourceLimited if overlay admission or Vulkan upload fails. State snapshots hold immutable inventory metadata.

For a selection spanning the antimeridian, the inventory can report an unwrapped east longitude. To fit it, copy the bounds and subtract 360° from east if it exceeds 180° before calling Actions::fitBounds.

Weather::inspect scans metadata without replacing a file. Sample with a GeoPosition in latitude, longitude order. The one-argument overload reads resident fields at the selected time. Explicit-time sampling requires an exact valid time and may decode synchronously. Run that overload outside interactive drawing and finish before destroying the engine.

## Coverage and limits

The decoder accepts regular longitude/latitude grids and spherical Lambert conformal grids with complete spacing and projection metadata. Unsupported messages have diagnostics in the inventory. Reduced Gaussian grids, rotated grids, other projections and ambiguous vector orientations are excluded. The field registry recognizes selected ecCodes parameter names and units. Multiple products of the same type at one timestamp are not averaged. The first eligible scalar and one matching component pair are selected. Run, grid, level, interval and member must agree within a vector. Model fields on different grids are sampled independently.

Interpolation uses grid centers. Vector components are rotated to earth coordinates before interpolation. Direction-only data uses a circular mean. Missing corners block interpolation. The renderer resamples into Web Mercator strips capped at 1536 by 1024 total texels. Marching squares retries on a coarser geographic grid if the pressure contours exceed 50,000 segments. Very fine structure can be lost at high magnification. Weather paints over chart artwork and below navigation and UI overlays.

The file and expanded stream limits are 1 GiB each. Compressed input uses temporary disk space. Each physical message is limited to 32 MiB, each grid to three million points and the inventory to fewer than 16,384 fields. A low-priority worker on Linux retains at most three prepared frames with a 96 MiB cache target. The selected field and requested contours get priority within the 40 MiB decoded array budget per frame. Optional readouts can be omitted when the frame fills. The cache counts decoded arrays, texture pixels and estimated contour storage. Decoder dictionaries, scratch buffers, inventory, in-flight work and the renderer's separately budgeted GPU uploads increase process memory. Cancellation is cooperative between library calls.

## Viewer captures

[Watch forecast playback](images/weather/playback.webm). These are Vulkan captures on Debian Trixie amd64 with Mesa llvmpipe. The atmospheric data are NOAA GFS, 2026-12-27 00 UTC, global 1° grid, leads 6, 12, 18, 24, 30, 36, 48, 60 and 72 hours. Only the wind and sea level pressure messages were extracted from the [public NOAA archive](https://registry.opendata.aws/noaa-gfs-bdp-pds/). Boston uses NOAA ENC US5BOSCD with the built-in simplified symbols. The [wave fixture](https://github.com/bareboat-necessities/bbn-chartplotter/blob/main/tests/weather/README.md) is from NOAA's West Coast forecast.

| Boston Harbor | Wind and labeled isobars |
| --- | --- |
| ![Boston ENC](images/weather/boston.jpg) | ![Atlantic](images/weather/pressure.jpg) |
| Significant wave height | Night |
| ![West Coast](images/weather/waves.jpg) | ![Night palette](images/weather/night.jpg) |
| 55° clockwise rotation | 55° tilt and 20° rotation |
| ![Rotated](images/weather/turned.jpg) | ![Tilted](images/weather/tilted.jpg) |
| Playback at 800×480 | Cursor sample |
| ![Controls](images/weather/controls.jpg) | ![Cursor](images/weather/cursor.jpg) |

| 0% | 40% | 100% |
| --- | --- | --- |
| ![Hidden](images/weather/opacity0.jpg) | ![Default](images/weather/opacity0.4.jpg) | ![Opaque](images/weather/opacity1.jpg) |

![Portrait controls at 360×640](images/weather/portrait.jpg)

The 1024×600 dusk capture below crosses 180° at 30° rotation and 40° tilt. It uses the 0.25° NOAA GFS forecast from the same archive and initialization at +6 hours.

![North Pacific across the antimeridian](images/weather/dateline.jpg)
