# Measuring prepared vector chart transitions

The target is less than 100 ms from the last input of a gesture to a frame
showing complete chart coverage at the requested camera. A cached download,
an extracted tile, an indexed dataset, a prepared mesh on disk and a resident
page are different states. Only the last two qualify for this test.

## Replaying the viewer

Use a private copy of a populated cache with the provider catalogue, the
prepared generations and the same portrayal settings as the viewer. Finish
preparation before timing. The test patch adds SDL input and frame timestamps
to a development build. It does not change the installed application.

```sh
git apply tools/vector_motion_profile.patch
cmake -S . -B build-motion -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" -DCHART_API_FEATURE_DATABASE=ON
cmake --build build-motion --target chartplotter
git apply -R tools/vector_motion_profile.patch

c++ -std=c++20 -shared -fPIC tools/benchmark_headless.cpp \
  -o build-motion/benchmark_headless.so $(pkg-config --cflags --libs sdl2 vulkan) -ldl
for region in ny amsterdam baltic; do
  LP_NUM_THREADS=6 python3 tools/benchmark_vector_motion.py \
    build-motion/chartplotter "$CACHE" "$region" \
    --headless build-motion/benchmark_headless.so --log "$region.log"
done
```

Set `CACHE` to an absolute path before running the loop. Omit `--headless` and
its argument to use a real display. Use `--online` to exercise live discovery
and nearby preparation separately. Keep the same data, hardware and rendering
options across builds. Check the logs for preparation, resource limits and
missing cells. A failed or incomplete sample must be reported.

The driver starts at 960 × 600 with one sample, three preparation workers,
basemap and relief disabled. It waits 1.2 seconds before sending keys and
between groups. Paired zoom steps are 130 ms apart and pan steps are 90 ms
apart. Each pan comprises eight 72-pixel steps. Timings include event queueing,
selection, page loading, drawing and the viewer's presentation call. They
exclude physical display scanout. The observer requires the selected and
rendered cameras to match, a complete plan, preferred chart geometry, no
temporary preview and no GPU resource limit. The driver independently checks
the final center and scale for each group.

| Fixture | Initial longitude, latitude | Initial scale | Gestures in order |
| --- | --- | --- | --- |
| NOAA New York Harbor | −73.98, 40.65 | 1:50,000 | Zoom out, zoom in, pan right, pan left |
| OSEA Amsterdam | 4.89, 52.38 | 1:9,750 | Zoom out twice, pan right, pan left, zoom in twice |
| OSEA Gulf of Bothnia | 20, 62.5 | 1:2,200,000 | Zoom in, zoom out, zoom in |

The following fixtures describe the historical measurements. For a new run, select available [OSEA 7 bands](openseamap.md#how-to-open-a-chart) and record the catalog generation.

The New York fixture used US4NY1AQ, US5NYCBG, US5NYCCF, US5NYCCG and
US5NYCDG. Amsterdam used OSEA v4 bands 5 and 6 with tile suffixes
`47500000_522500000`, `42500000_520000000`, `45000000_522500000`,
`45000000_525000000` and `50000000_522500000`. The Baltic fixture crossed
20° E with `b1_0_600000000`, `b1_150000000_600000000`,
`b2_150000000_600000000` and `b2_200000000_600000000`. The two band 2
pages cover opposite sides of the seam.

## Reference run

Three alternating runs per build and region on Linux amd64 used GCC 14.2
and Mesa llvmpipe (LLVM 19.1.7, six rendering threads). Each run launched
a new viewer. Offline runs used installed generations and catalogues with
raw OSEA packs held outside the cache to isolate prepared-page performance
from new offscreen imports. Both builds used the same observer.

| Region | Median at f3cf8d5 | New median | Under 100 ms before | Under 100 ms after | Slowest after |
| --- | ---: | ---: | ---: | ---: | ---: |
| New York Harbor | 139 ms | 56 ms | 0/12 | 8/12 | 184 ms |
| Amsterdam | 121 ms | 62 ms | 3/12 | 10/12 | 154 ms |
| Gulf of Bothnia | 283 ms | 112 ms | 0/9 | 3/9 | 158 ms |

The first Baltic zoom still took a median 156 ms. The return zoom took
90 ms and the repeat zoom took 112 ms. These are small software Vulkan
samples. They do not establish a worst-case bound or predict Raspberry Pi
performance. The rendering changes also passed byte-for-byte image comparisons
at both Amsterdam scales, New York Harbor and the two-sided Baltic view.
