# Regional terrain input tests, 22 December 2026

In the earlier [East](https://github.com/bareboat-necessities/bbn-charts-packs/actions/runs/51000870383/job/157459283253) and [North](https://github.com/bareboat-necessities/bbn-charts-packs/actions/runs/51000870383/job/157459283262) generation jobs, individual NOAA and GEBCO requests continued up to the 350-minute limit. These tests cover bulk source acquisition during generation. For the current division between regional terrain and chart depth references, see [Pack v5](../terrain-architecture.md#regional-chart-depths-in-pack-v5). Interactive transfers still request individual tiles.

## GEBCO 2026

The native planner keeps each tile, stride, padded area, source identifier grid and global sample alignment. The exporter orders adjacent crops together, fetches each bounding window on demand and extracts integer sample ranges without interpolation. An edge query clipped at the antimeridian keeps its individual URL. A different service lattice or unsupported NetCDF output driver falls back to the original tile request.

A local Linux amd64 comparison used 12 actual tiles from [CEDA](https://dap.ceda.ac.uk/thredds/ncss/grid/bodc/gebco/global/gebco_2026/ice_surface_elevation/netcdf/GEBCO_2026.nc?var=elevation). For each zoom the test used two adjacent columns in each of the following rows.

| Zoom | Norwegian columns and row | Western date-line columns and row |
|---|---|---|
| 10 | 529–530, 301 | 1–2, 110 |
| 9 | 264–265, 150 | 1–2, 55 |
| 8 | 132–133, 75 | 1–2, 27 |

The two paths matched on 230,004 integer samples across 24 grids, including source classifications. All six affine coefficients agreed within 1e-9 degrees. Each elevation crop and companion passed the application’s paired-grid check. The grouped path made 12 requests for these pairs versus 24 individual requests.

The original North footprint planned 150,651 GEBCO crops per product. Sorting its existing plan yielded 1,089 groups and 1,294 edge requests per product. Pacific had 73,170 crops, 624 groups and 818 edge requests. These are counts from the native planner. They exclude retries and fallback and do not measure complete generation times.

## NOAA Coastal Relief Model

During bulk generation a temporary directory holds only the [NOAA GeoTIFF volumes](https://www.ngdc.noaa.gov/mgg/coastal/crm/data/geotiff/cudem/) touched by a region. The reader checks archive size, raster layout, position, scale and NoData. It extracts selected rows and columns directly on the existing DAP2 sampling lattice. No archive is bundled into the terrain pack.

| Volume | Observed bytes | Dimensions | Blocks |
|---|---:|---|---|
| 1 (2023) | 1,324,076,523 | 43,200 × 25,200 | 256 × 256 |
| 7 (2025) | 1,149,694,240 | 22,500 × 25,200 | full rows |
| 8 (2025) | 1,150,469,021 | 18,900 × 18,000 | full rows |
| 9 (2023) | 202,896,430 | 13,500 × 7,200 | 256 × 256 |
| 10 (2023) | 638,578,812 | 27,000 × 18,000 | 256 × 256 |

The metadata check used HTTP ranges for the directories of all five archives. For the failed East tile `10/311/388`, a separate local test also fetched all five required rows of compressed blocks from volume 1. The resulting crop and the retried [DAP2 request](https://www.ngdc.noaa.gov/thredds/dodsC/crm/cudem/crm_vol1_2023.nc.dods?z%5B2250:6:3330%5D%5B22740:6:24144%5D) produced identical 106,086-byte GeoTIFFs with SHA-256 `1d6e4dbeeea9878d6c6c25edcc2bc81dfe032db4b754dca030f0d6e6a72940be`. This test did not measure full archive transfers or regional generation.

Local native relief and NOAA CRM tests passed, including offline NetCDF and sparse GeoTIFF fixtures. These are source-access tests only. Do not use this data for navigation or safety at sea.
