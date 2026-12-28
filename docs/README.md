# BBN Chartplotter documentation

Start with [installation and the chart gallery](../README.md), then [set up the viewer](setup.md) and choose charts for your area. A new profile uses packs-only mode. To fetch charts as you pan, select **Online** in Setup or start the viewer with `chartplotter --online`.

## Use the viewer

| Task | Guide |
| --- | --- |
| Install charts on a device or USB drive | [Prepared packs](packs.md), [offline installation](packs.md#usb-and-offline-use) and [updates](packs.md#maintenance) |
| Choose a source or import local files | [User guide](user-guide.md#choose-a-chart), [provider access](chart-provider-access.md) and [OpenSeaMap](openseamap.md) |
| Download a limited area and check the cache | [Offline preparation](user-guide.md#prepare-for-offline-use) and [resource limits](user-guide.md#resource-limits) |
| Adjust the display | [Chart portrayal](user-guide.md#chart-portrayal), [indicators](navigation-overlays.md), [basemap](user-guide.md#basemap) and [relief](user-guide.md#relief) |
| Inspect a position | [Geographic queries](geographical-queries.md), [tides and currents](tides-and-currents.md) and [station providers](hydrographic-providers.md) |
| Plan a passage | [Route editor](routing/route-editor/README.md), [vessel profiles](routing/vessel-profiles.md) and [routing limits](routing/limitations.md) |
| Export a chart or preview a GPX file | [Snapshots and PDFs](user-guide.md#snapshots-and-pdfs) |

Community charts, modeled depths and route proposals are for evaluation. Check current official charts and notices. Missing evidence cannot establish safe passage.

## Build or embed the engine

- [Build and test on Debian or Windows](development.md) and [install the C++20 SDK](facade/getting-started.md).
- [Connect a host application](facade/README.md), [supply position fixes](navigation-api.md) or [calculate and validate routes](routing.md).
- Review the [feature store](feature-storage.md), [spatial metadata](chart-spatial-metadata.md), [routing index](routing/sqlite-storage.md) and [terrain architecture](terrain-architecture.md).
- Check [benchmarks](benchmarks.md), [runtime reliability](runtime-reliability.md), [basemap validation](basemap-visual-validation.md) and [regional routing tests](routing/regional-validation.md). Measurements apply to the versions and workloads stated in each report.

See [OSEA attribution](OSEA-NOTICES.md), [dataset provenance](OSEA-DATA-PROVENANCE.md), [relief providers](world-relief-providers.md) and [datum boundaries](relief-datum-boundaries.md) for source-specific limits.
