# Scale-dependent portrayal validation

The comparison workflow builds the pull request and its base commit independently on Debian Trixie. Apply the `scale-portrayal` label to capture paired Vulkan frames and the performance manifest on amd64 and arm64. The `runtime-reliability-inland` label adds live NOAA, ELWIS and USACE scenarios to the existing AddressSanitizer and UndefinedBehaviorSanitizer runs. The standard Debian Trixie workflow uploads an install-tested `.deb` per architecture for each pull request.

## Matched captures

The suite projects the common geographic center to EPSG:3857 and divides the requested ground resolution by the center latitude cosine to derive the projected resolution. Each pair uses the same 1,200 × 800 viewport, day palette, traditional symbols, ENC source bytes, catalogue and independent OSM basemap installation. Flat captures verify the actual EPSG:3857 extent reported by each renderer. Archive hashes, build revisions, extents, per-frame profiles and separate preparation measurements are recorded in `manifest.json`. Unavailable sources are recorded in the artifact and make the comparison job fail after the remaining regions finish.

| Coverage | Data | Ground resolution in m/px |
| --- | --- | --- |
| Gulf of Mexico and Florida Straits | NOAA marine ENC, including Dry Tortugas | 4610, 2000, 1000, 500, 250, 50 |
| Caribbean and San Juan approaches | NOAA marine ENC | 1000, 100, 10 |
| US East Coast and New York Harbor | NOAA marine ENC across usage bands | 4610, 2000, 1000, 500, 250, 100, 50, 10, 2, 0.5 |
| Boston Harbor and marina approaches | NOAA marine ENC | 100, 10, 2, 0.5 |
| Open Atlantic off New Jersey | NOAA marine ENC | 500, 100, 10 |
| Open Pacific isolated rocks | NOAA marine ENC, `US1GLBAA` | 1000, 100, 10 |
| Rhine and Mississippi | ELWIS and USACE Inland ENC, respectively | 100, 10, 2, 0.5 |
| Amsterdam approaches on the North Sea Canal | Rijkswaterstaat CC0 Inland ENC | 250, 100, 10, 2 |
| Helsinki and northern Norway | OSM geographic controls, with local ENC input supported | 250, 100, 10, 2 |

The Helsinki and northern Norway controls exercise the same ground resolution as lower-latitude views. For nautical portrayal at those locations the suite accepts an authorized local, unencrypted exchange set through `--enc-dir`. Official Finnish and Norwegian ENCs are typically distributed through licensed channels. [Finnish ENC distribution](https://www.traficom.fi/en/hydrography/sale-and-distribution-nautical-charts/distribution-official-electronic-navigational-chart-enc-data) · [Norwegian ENC distribution](https://www.kartverket.no/en/at-sea/nautical-charts/elektroniske-sjokart-enc) · [Rijkswaterstaat Inland ENC dataset](https://data.overheid.nl/en/dataset/3482b76e-d53f-42c4-98a2-7500f708b190)

The Amsterdam workflow uses the western North Sea Canal cell `1R7NK000`. Two neighboring cells hit the base revision's area pattern repetition limit during preparation.

The amd64 workflow also requests selected OpenCPN NOAA references using the same input exchange sets, camera center and Mercator scale. OpenCPN uses its own symbology and chart quilting. Reference captures report the requested camera settings and the OpenCPN version. Optional reference failures appear in the manifest.

## Reproduction

```bash
xvfb-run -a -s '-screen 0 1400x1000x24 -noreset' \
  python3 tools/compare_scale_portrayal.py before/chartplotter build/chartplotter evidence \
  --work-dir capture-cache --basemap-cache /path/to/prepared-cache \
  --orientations --motion --check-settings
```

Use `--region new-york --scale 4610 --scale 10` for a shorter run. `--noaa-seed`, `--inland-seed`, `--rws-archive` and `--catalogue` allow the same source bytes to be reused. The tool prints source and capture failures, preserves the corresponding logs, and checks that all chart mesh files retain their sizes and modification times on warm reopen, after rotation and tilt, and after all three new declutter configurations. The settings check also requires pixel-identical captures from a default native launch and `--declutter standard` in New York at 4,610 ground m/px and Boston at 10 ground m/px. The interaction run replays the same pan, zoom, rotation and tilt input sequence against each build and checks that prepared meshes were reused.

## Measurement interpretation

Cold preparation starts with downloaded source archives and no prepared ENC meshes. Warm preparation reopens the same cache. These phases share the host filesystem page cache. Block I/O counters are process-accounting observations and can be zero for page-cache reads. Frame workloads use Vulkan renderer timing through presentation, so software Mesa performance and host scheduling affect these values. The manifest also reports mean CPU cores active within the process, peak RSS, managed CPU and Vulkan allocations, and prepared mesh bytes. The candidate renderer reports last-layout annotation counts, accumulated layout time, and cumulative vector upload bytes. When applicable, the workflow applies a measurement-only patch to the baseline so it reports frame p99, layout time, vertex transfer volume, and legacy-group counters. Legacy grouping is measured after tile-scale filtering, while the candidate measures each range at scale evaluation. These counts have different units. [Legacy profiling patch](../tools/scale_baseline_profile.patch)

Hosted arm64 uses software Vulkan on a general-purpose runner. Raspberry Pi 4/5 measurements require running the same workload on physical hardware with a hardware Vulkan driver.

## Local paired results

The figures below come from the same Debian Trixie amd64 host using Mesa llvmpipe, with 120 rendered frames requested for each of the initial workloads. The instrumented baseline uses the `4268616` source tree. Frame durations include presentation.

| View | Baseline p50 / p95 / p99 ms | Candidate p50 / p95 / p99 ms |
| --- | ---: | ---: |
| Gulf, 4610 m/px | 209.04 / 371.61 / 415.49 | 172.19 / 260.10 / 273.48 |
| New York, 4610 m/px | 227.52 / 435.38 / 595.16 | 176.54 / 324.59 / 499.88 |
| New York, 10 m/px | 90.23 / 205.60 / 396.01 | 85.72 / 153.57 / 236.41 |
| Boston, 2 m/px | 33.03 / 39.16 / 226.73 | 33.45 / 49.58 / 153.32 |
| Boston, 2 m/px, 150-frame repeat | 39.30 / 65.51 / 104.82 | 35.70 / 68.41 / 181.49 |

The initial Boston p95 rose by 10.42 ms while p99 improved. The repeat showed a 2.90 ms increase in p95 and a higher p99, illustrating the variability of the close-scale software Vulkan workload. Hardware-rendered harbour performance remains unverified. Prepared mesh sizes for the seven New York cells grew from 20,068,690 to 20,331,237 bytes. Switching between Standard, Overview, and Full reused those prepared meshes.

The wide New York frame retains a compact magenta cluster of applicable Display Base isolated dangers. Those required symbols may overlap when their chart positions project near each other at continental scale.
