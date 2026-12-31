# Radar echoes

[Engine plan #360](https://github.com/bareboat-necessities/bbn-chartplotter/pull/360) ·
[Helm plan #5](https://github.com/bareboat-necessities/bbn-chartplotter-front-end/pull/5) ·
[Issue #300](https://github.com/bareboat-necessities/bbn-chartplotter/issues/300)

The full C++20 SDK exposes `Engine::radar()` and advertises `capabilities().radar`. The camera-only build excludes the service. Check `status(id).attached` before expecting an image. A data-only engine accepts observations without a display. It opens no connections and stores no echoes in chart packs, caches, picking, routing or depth queries.

## Feed a source

The [public sample](../../examples/radar-sample/main.cpp) shows a complete sweep, a second channel and a sparse sweep. Contract version 1 is in [radar.hpp](../../src/facade/include/chart_api/chart/radar.hpp). Keep a stable ID per service root, radar and range channel. Assign a positive, strictly increasing generation per ID, including after release. On reconnect, seek, range, grid or legend change, configure the next generation before submitting its first row. A rejected configuration leaves the previous one unchanged.

```cpp
using namespace chart_api::chart;
using namespace std::chrono_literals;
auto& radar = engine.radar();
RadarSource scanner{"bridge/A", 1, 2048, 1024, false, false,
    {{}, {EchoKind::intensity, 0, 232, 10, 255}}};
radar.configure(scanner).value();
RadarSpoke east;
east.angle = 0;       // bow
east.bearing = 512;   // true east, already corrected
east.antenna = GeoPosition{0, 0.0000898315284};
east.rangeMeters = 1000;
east.samples.resize(1024);
east.samples.back() = 1;
east.sequence = 1;
east.received = std::chrono::steady_clock::now();
east.deadline = east.received + 4s;
radar.submit({"bridge/A", 1, {east}}).value();
```

- Call configure, style, invalidate, clear and release on the engine thread. Only submit and status are safe on the producer. Stop and join producers before destroying the engine. Shutdown closes ingestion. Invalidation retains the reason and generation. Release frees a source slot and retains a generation watermark.
- Assign sequence in capture order, before dispatching asynchronous work. For an ordered stream use the message and spoke order. An unordered feed without a reliable key must be rejected by the host. Receipt time determines age only. A lower sequence, duplicate or older observation timestamp cannot overwrite a newer row, even after expiry.
- Slots turn clockwise from bow or true north. Zero is valid. Samples cover [0, rangeMeters] inclusive. The host supplies a WGS84 antenna fix and true bearing for each row. Only the host can derive these, using fresh, time-aligned navigation, true heading and a known GPS offset. Never apply a second offset. COG cannot replace heading. Mark derived fields. Bound the monotonic deadline by the oldest dependency. Invalidate on registration loss.
- `submit` validates the entire batch, then copies rows into a mailbox per true slot. Only the latest accepted row per slot survives. A frame takes shared immutable references and drops the producer lock before GPU work. The two fenced frames hold packed 8-bit indices and local projected WGS84 nodes in host-visible storage buffers. Camera motion changes push constants. Opacity and theme change the legend. Each active channel costs one instanced draw. Sparse intervals require sequential captures within 100 ms and at most min(16, N/256) slots. Other gaps remain unpainted. The vertex shader rotates the projected radius to each angular boundary. It subdivides wide sectors to keep adjacent edges within 1.41° on small grids.
- Limits are two simultaneous sources, 256 distinct IDs per engine lifetime, 4–8192 slots, 2–4096 samples, 8 MiB grid per source, 1–256 legend entries, 512 rows per batch and 500 km maximum range. The sample buffers plus geometry need at most about 12.2 MiB per channel per frame, subject to the renderer budget. Diagnostics count sample bytes retained and bytes written for row data, geometry and palettes. They include clearing an expired instance and any nodes written before a projection failure. They exclude allocation zeroing. An unsuccessful presentation leaves a redraw pending and still counts completed writes. A change in the GPU limit flag publishes a status event without forcing a new draw. `limited` indicates a GPU constraint or an unsupported projected row. The water plane uses up to 64 geodesic segments per row, so very long ranges at extreme zoom can show chord error. Latitudes outside Web Mercator are unsupported.
- Process events, call rendering update and respect `needsFrame()` and `nextDeadline()` even during network silence. Subscribe to `RadarChanged` to inspect coalesced source changes. Repainting never extends deadlines. Managed symbols belong to the host. Radar is drawn after weather and before chart annotations, user overlays, navigation and host UI. The NOAA raster overlay is an exception for native annotations. When drawn, that raster covers the native chart including its labels and soundings, with radar above the composite. Toggling radar thus preserves the raster's position relative to native labels.

## Reproduce

Configure the full SDK with `-DCHART_API_BUILD_EXAMPLES=ON -DCHART_API_BUILD_TESTS=ON`. Build `radar-tests` and `radar-sample`. Run `ctest -R facade-radar` and the sample without arguments for headless checks. With an SDL Vulkan display, run `radar-sample --capture` to check projected cardinals in a split viewport across the date line at 70° N, and `radar-sample --bench` for the synthetic 800 × 480 path. The benchmark uses 5 warmup and 40 measured frames per configuration. It measures host time through frame submission, including synthetic receive work, with a simulated 24 rpm feed. Display scanout and antenna latency require separate instrumentation.

The shared fixtures use a last-bin return at 1,000 m and N=2048. At the equator, a 10 m east offset is 0.0000898315284° longitude. A turn from heading 0° at (-0.00904369477°, 0°) to 90° at (0°, -0.00898315284°) with bow slot zero observes the same buoy at (0°, 0°) within 1 mm before projection. Sparse N=8192 uses 8184, 8188, 0, 4, 800. The long gap stays open. Tests also alternate 2,000 and 500 m generations, inject delayed work, withdraw registration and expire a stationary feed.

## Validation on Debian 13 amd64

The installed SDK sample retained 2,048 rows (2,097,152 bytes) headlessly. Its Vulkan capture check looks for a known category within one pixel of each projected cardinal point in both axes. The input uses a finite patch of bins around each reference. The check requires those echoes to vanish when hidden, return on reattachment, then disappear on clear. It also checks a four-slot sweep every 5° at 950 and 1,050 m for a 1,000 m range and counts the mapped bytes for a sector that crosses the Mercator limit. These are synthetic marks on a graticule with no chart loaded. The helm integration uses a local NOAA chart.

[North up](radar/radar-0.png) · [90°](radar/radar-90.png) · [Hidden](radar/radar-hidden.png)

![Radar marks across 180° longitude with 37° chart rotation and 45° tilt](radar/radar-37.png)

The following baseline from [a4cd888](https://github.com/bareboat-necessities/bbn-chartplotter/commit/a4cd888191b89924e7de5b0ae50881ed0cd3ed06) predates the sector geometry and upload counter fixes. It used `radar-sample --bench 240` on Mesa llvmpipe (LLVM 19.1.7) under Xvfb, with an unoptimized build in a shared cloud VM. Each case uses the same rotating camera over the graticule. The sparse source emits every fourth row except for an intentionally missing quadrant. CPU is process time divided by wall time, so 100% represents one core. GPU bytes are renderer accounting for the entire scene. Mapped bytes count all writes reported during the measured interval, which grows longer on slower cases.

| Source | Median ms | p95 ms | CPU | GPU bytes | Retained sample bytes | Mapped bytes | Drops |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Off | 6.84 | 17.05 | 215% | 3,922,784 | 0 | 0 | 0 |
| Single | 25.35 | 59.80 | 227% | 8,332,128 | 2,097,152 | 17,168,308 | 0 |
| Dual | 68.06 | 277.85 | 214% | 12,741,472 | 4,194,304 | 92,892,536 | 0 |
| Sparse | 21.65 | 54.58 | 221% | 21,554,016 | 1,573,888 | 11,623,944 | 0 |

The dual-source run had long frame stalls. The synthetic producer runs on the frame thread and feeds a catch-up burst after a stall. Zero mailbox drops here cannot establish a live connection's throughput. Repeat on Pi 4 and 5 with an independent producer before setting a frame budget. Physical GPU, high-DPI display, extended soak, and instrumented receive-to-display latency remain unverified.

The camera-only suite, full facade tests (including navigation, weather and storage), viewer build and offline Vulkan window test with ENC and BSB fixtures also ran locally. The window test used built-in symbols because the optional portrayal catalogue was absent.
