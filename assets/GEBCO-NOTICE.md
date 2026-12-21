# GEBCO 2026 terrain data

The offline package `gebco-2026-medium.nc` is a reduced-resolution copy of the GEBCO ice-surface
elevation grid. It contains 5,400 × 2,700 signed metre samples at a spacing of
4 arcminutes. The CEDA subset service selected every 16th row and column from
the 15 arc-second source. The file contains topography and bathymetry. Heights
are approximate and have no verified conversion to local chart datums.

`gebco-2026-bootstrap.sqlite3` contains the root and four first-level
heightfields derived from this copy on the chartplotter's global sample lattice.
The same attribution and usage terms apply.

**Do not use this grid for navigation or safety at sea.** Nautical soundings,
contours and hazards come from the nautical chart. GEBCO, IHO and IOC do not
endorse Chartplotter. The data are provided as-is and their accuracy,
completeness and fitness for any use are unguaranteed.

GEBCO makes the grid available in the public domain and permits redistribution
and adaptation with acknowledgement. The full terms and disclaimer accompany
the official release. [GEBCO 2026 release and terms of use](https://www.gebco.net/data-products-gridded-bathymetry-data/gebco2026-grid)

## Attribution

GEBCO Bathymetric Compilation Group 2026 (2026). *The GEBCO_2026 Grid – a
continuous terrain model for oceans and land at 15 arc-second intervals*.
NERC EDS British Oceanographic Data Centre NOC.
[DOI 10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa](https://doi.org/10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa)

[CEDA subset request](https://dap.ceda.ac.uk/thredds/ncss/grid/bodc/gebco/global/gebco_2026/ice_surface_elevation/netcdf/GEBCO_2026.nc?var=elevation&north=90&south=-90&west=-180&east=180&horizStride=16&accept=netcdf)

SHA-256 of the supplied file is
`573db6982a6a162eb895202a2b80abc4f94ec86a18acc7ac979a628137e017be`.

The original [16 arcminute subset](https://dap.ceda.ac.uk/thredds/ncss/grid/bodc/gebco/global/gebco_2026/ice_surface_elevation/netcdf/GEBCO_2026.nc?var=elevation&north=90&south=-90&west=-180&east=180&horizStride=64&accept=netcdf) remains a test input in `gebco-2026-coarse.nc` (SHA-256 `c5a2e959737555cb4c4b1682870eb34dac6477c3e57cbcda0df16ee097dd461b`).
