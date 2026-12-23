# OSEA v6 data provenance, licenses, and use boundaries

Reviewed 2026-12-21. OSEA is an unofficial community geographic database with independent supplementary depth layers. **For reference and evaluation only. Not for navigation, route-clearance decisions, or safety at sea.** The absence of a depth, reef, obstruction, or hazard is not evidence that it is absent in the real world.

## Which data is used and why

The list describes the reviewed source configuration, not a promise that every source covers every cell or that every proposed source is already published. The exact edition and digest in each release catalog and the [source registry](https://github.com/bareboat-necessities/osm-chart-tiles/blob/05b6af4ff13a4ae9d7c5ab6c8c390b363e9ee727/config/bathymetry.json) govern the corresponding attachments.

| Source | Data incorporated | Rights / basis for redistribution | Conditions and limitations |
| --- | --- | --- | --- |
| [OpenStreetMap](https://www.openstreetmap.org/copyright), including [OpenSeaMap](https://www.openseamap.org/) seamarks; extracts via [Geofabrik](https://download.geofabrik.de/) and [BBBike](https://download.bbbike.org/osm/bbbike/) | Coastlines, water, objects, names, seamark tags, selected land context | [ODbL 1.0](https://opendatacommons.org/licenses/odbl/1-0/) | Visible attribution, derivative database share-alike and corresponding machine-readable access. Geofabrik and BBBike are delivery services, not independent licenses over OSM content. |
| [OpenCPN OSMSHP 2024.4](https://github.com/chartcatalogs/shapefiles/releases/tag/2024.4) | OSM-derived broad-scale coastline geometry | ODbL; preserve OSM provenance and credits | Independent from depth measurements. Geometry is simplified and clipped. |
| [Natural Earth](https://www.naturalearthdata.com/about/terms-of-use/) | Global geographic context | Public domain | Retain provenance. No bathymetric sounding inference. |
| [GEBCO 2026](https://doi.org/10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa) | Global/regional coarse depth context | Public domain, [GEBCO terms](https://www.gebco.net/data-products/gridded-bathymetry-data) | Observe non-navigation/safety warning, acknowledge GEBCO and no endorsement. 15 arc-second grid is not survey resolution. |
| [Geoscience Australia 250 m](https://doi.org/10.26186/151280), [Perth 30 m](https://doi.org/10.26186/151514) | Reviewed Australian compilation and regional subset | CC BY 4.0; [source-specific notices](OSEA-NOTICES.md) include AHO and CSIRO contributions | Credit Commonwealth and contributors, record changes, retain datum and original limitations. |
| [NIED Global tsunami Terrain Model](https://doi.org/10.17598/NIED.0021) | Selected Japanese grid windows | CC BY 4.0 for NIED's released composite | No direct extraction of independently restricted upstream data; unverified native datum, no fabricated soundings. |
| [PANGAEA HE622 Helgoland](https://doi.org/10.1594/PANGAEA.972152), [Sylt](https://doi.org/10.1594/PANGAEA.972153) | Historical survey-derived contours | CC BY 4.0 | Credit authors, transformations, original date and MSL reference. Historical data is not a current navigation chart. |
| [Peterborough to Port Fairy](https://ecat.ga.gov.au/geonetwork/srv/api/records/03bd98e0-ea5f-4071-bb4a-d87ec9232d5e) | 2 m survey-derived MSL grid, clipped to reviewed record bounds and resampled | CC BY 4.0, Deakin University / GA / AusSeabed | Historical 2018 survey-derived model; non-navigation and no soundings. |
| [BAW Trave](https://doi.org/10.48437/0bda38-efde51) | Derived 5 m raster samples from 1 m XYZ compilation | CC BY 4.0, Dr. Guntram Seiß, BAW | DHHN92 NHN, not a low-water datum; interpolated and historical inputs; contextual only. |
| [BSH Baltic 10 m DTM](https://gdi.bsh.de/de/metadata/Digital-Terain-Model-of-the-Baltic-Sea-10-m.xml) | Masked modeled Baltic depth | CC BY 4.0, credit Quelle: Bundesamt für Seeschifffahrt und Hydrographie | No navigational use; unknown vertical reference; mixed 1981–2025 observations and historical charts. |
| [NIED Whole Japan](https://kiyuu.bosai.go.jp/GtTM/) | Fifteen independently hashed native-node windows covering priority islands, northern Hokkaido and missing regional gaps | CC BY 4.0, N. Chikasada (2020) | Mixed native models and GEBCO infill; unverified source reference and survey accuracy. |
| [GA Sydney Harbour 2004 and 1997](https://doi.org/10.26186/151176) | Historical multibeam-derived 2 m and 16 m contextual models | CC BY 4.0, © Commonwealth of Australia (Geoscience Australia) 2026 | EGM2008 preserved; not for navigation or individual soundings. |
| [NSW OEH multibeam surveys](https://portal.aodn.org.au/search?uuid=60160b01-8ffc-45ce-a6f4-ee70ce391ec6) | Selected 1–2 m Middle Harbour, North Head, Northern Beaches and Bouddi–Hawkesbury grids | CC BY 4.0, NSW Office of Environment and Heritage / HABMAP, Australian Ocean Data Network | AHD preserved; sparse model cells only, no interpolation or individual soundings; historical and not for navigation. |
| [GA Carnarvon Shelf / Ningaloo 2008](https://doi.org/10.4225/25/53D9AEBBCE1D3) | Six historical 3 m multibeam-derived contextual models | CC BY 4.0, © Commonwealth of Australia (Geoscience Australia), Spinoccia and Huang; AIMS RV *Solander* | MSL tide correction and valid footprints preserved; no navigation or individual soundings. |
| [Port Phillip drift algae](https://ecat.ga.gov.au/geonetwork/srv/api/records/812e35e0-850f-4f85-a5e1-9684c02aee2f), ties and Portsea Hole; Cockburn Sound and Rottnest | Historical survey DEMs in EGM2008, pinned separate raster members | CC BY 4.0, Deakin University, GA, CSIRO and partners; source links and credits in notices | Model display only, valid pixels, no individual soundings. |
| [Victorian Coastal Nearshore Bathymetry 20 m](https://discover.data.vic.gov.au/dataset/victorian-coastal-nearshore-bathymetry-20m-resolution-dem-5m-contours) | Pinned numeric 20 m coastal model, including Western Port, with NoData preserved | CC BY 4.0, State of Victoria / Future Coasts Program | Unstated vertical reference retained as unverified; no conversion or soundings; historical and not for navigation. |
| [CSIRO Queensland estuary topobathymetry](https://doi.org/10.25919/1xzm-pw88) | Six bounded 5 m windows for priority waters from Moreton Bay to Cairns | CC BY 4.0, Branson, Hally and Steven / CSIRO | AVWS preserved; only negative quality-mask classes 1–5 retained; interpolation, base-water and land excluded; modeled and not for navigation. |
| [Northern GBR research tracks](https://ecat.ga.gov.au/geonetwork/srv/api/records/55963a34-01ba-48e7-a011-f601a1452305) | 64 m MSL model from separate research expedition | CC BY 4.0, JCU/SOI/GA | Does not include the protected GBR compilation. |
| [Moreton approaches](https://ecat.ga.gov.au/geonetwork/srv/api/records/517bebf4-b382-4b89-bb18-ae19ff78c1d3) and [Gulf St Vincent North](https://ecat.ga.gov.au/geonetwork/srv/api/records/ccff6791-6278-46d1-960d-71651381febc) | Public 30 m MSL SDTP GeoTIFF members only | Explicit CC BY 4.0, Commonwealth of Australia (AHO), Fugro and GA | Separately restricted full-resolution originals and CSAR excluded; contextual only. |
| [Darwin Harbour 2010/2011](https://ecat.ga.gov.au/geonetwork/srv/api/records/13e25bed-e904-8e8d-e053-10a3070a2e6d) | Pinned 1 m ASCII survey DEM streamed at original 5 m lattice points | CC BY 4.0, original Commonwealth of Australia 2012 attribution retained | MSL, historical survey, no individual soundings. |
| [Shark Bay](https://ecat.ga.gov.au/geonetwork/srv/api/records/b007da9a-8cd0-44c0-96e9-c645a879d2e8) | 10 m optical SDB model, EGM2008 | CC BY 4.0, UWA/GA | Approximate accuracy, no shallow 2/3 m levels; contextual only. |
| [Raine Island expedition GA4873](https://ecat.ga.gov.au/geonetwork/srv/api/records/f153e8a0-97c2-492f-8472-d8a1369647fa) | Twelve EGM2008 survey-track models, 2–64 m delivered grid spacing | CC BY 4.0, JCU/SOI/GA | Partial source coverage, no extrapolation or surveyed soundings. |
| [Hobart](https://ecat.ga.gov.au/geonetwork/srv/api/records/da5648c9-6847-45f1-83ed-9768a49a49ba) and [Rottnest](https://ecat.ga.gov.au/geonetwork/srv/api/records/fc6a30f8-81fc-406a-9b1d-e8e283bfb0f2) AHO calibration sites | 0.5/1 m published MSL GeoTIFFs only; custom ITRF2014 UTM55S and WGS84 UTM50S | Explicit CC BY 4.0, AHO/GA | Small calibration sites, no complete harbor coverage; excludes ellipsoid-only and unverified CSAR products. |
| [TrilaWatt](https://doi.org/10.48437/366eab-3640c8) | 10 m annual Wadden Sea models, DE and NL 2021 / DK 2020 | CC BY 4.0, Peter Milbradt and Diego Pineda / BAW | DHHN2016, historical interpolated morphology; not a chart datum or sounding survey. |
| [Kartverket 50 m](https://kartkatalog.geonorge.no/metadata/uuid/8896c751-f3e0-4e4c-86e2-7579cea1f111) | Reviewed Norwegian coastal windows | CC BY 4.0 | Attribution, variable resolution and unverified vertical reference. |
| [Syke inland depths](https://www.syke.fi/en/environmental-data/downloadable-spatial-datasets) | Selected Finnish lake contours | CC BY 4.0 | Historical contours, local lake reference, not coastal coverage. |
| [BSH 50 m North Sea and Baltic](https://gdi.bsh.de/en/feed/Elevation-Bathymetry.xml) | Modeled contours and areas relative to DHHN2016 | [Datenlizenz Deutschland – Namensnennung – Version 2.0](https://www.govdata.de/dl-de/by-2-0), source links and modification notice in OSEA-NOTICES.md | Mixed vintages, no nautical chart datum or surveyed soundings. Excludes nautical WMS and ENC layers. |
| [EMODnet European DTM 2024](https://doi.org/10.12770/cf51df64-56f9-4a99-b1aa-36b8d7b743a1) | Selected Baltic and Mediterranean composite LAT grid subsets, generalized to depth contours and areas | [Official product metadata](https://erddap.emodnet.eu/erddap/info/bathymetry_dtm_2024/index.html) expressly allows free use and redistribution; credit the consortium under its published terms | Separate dataset warning specifically excludes navigation/safety-at-sea use. OSEA uses these as non-navigational contextual visualization only; partial-survey pattern and explicit warning remain. Nominal grid spacing ~115 m, effective resolution is often worse. No inference of surveyed soundings. |
| [RV Littorina L13-20](https://doi.org/10.1594/PANGAEA.938628) | Narrow Fehmarn Belt research strip | CC BY 4.0 | Unknown vertical reference. No soundings or safety assessment; do not extend past the raster footprint. |
| [SOCIB coastal topobathymetries](https://doi.org/10.5281/zenodo.20379067) | Cala Millor, Muro and Son Bou 10 m grids, selected pinned 2024 survey times | CC BY 4.0 | Credit researchers and SOCIB, preserve geoid reference and QC status. Gridded values are interpolated, not charted soundings. |

CC BY sources use [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) unless explicitly noted. The source-specific citations, dates and transformation records are packaged in [OSEA-NOTICES.md](OSEA-NOTICES.md) and catalog headers. The ODbL geography and separately licensed OH6 attachments are independently encoded; the MIT software license does not relicense the data. Combining layers for display does not eliminate the original obligations.

## What is not redistributed

| Source/category | Reason |
| --- | --- |
| [Baltic Sea Bathymetry Database](https://www.bshc.pro/data/) | Additional restrictions explicitly exclude electronic chart display and route planning; a disclaimer cannot remove those restrictions. |
| German BSH nautical products | Explicit navigation prohibition or separate chart-product terms; excluded pending product-specific clearance. |
| Unreviewed EMODnet high-resolution inventory | Individual licenses, third-party contributions, datum and coverage need separate review. Only the three separately reviewed EMODnet-created composite grids named above are admitted; no blanket approval is inferred. |
| RWS exchange sets | Standalone approved RWS grids are included, but the separate mixed-source Inland ENC exchange sets remain excluded. |
| Traficom coastal bathymetry | The official limited hydrographic-data license requires a permit and excludes commercial use and navigation. No broader redistribution right was inferred. |
| Danish DDM50 v2 | Official terms permit copying, publishing and derivatives with attribution and a navigation prohibition, and the current model documents 50 m, EPSG:3034 and DKMSL(2022). The December 2026 Download API requires an account API key and temporary job URLs, so no reproducible public source digest can yet be pinned. |
| Spanish MBAR24 | The official license is CC BY-NC 4.0 and download requires registration and purpose acceptance. Its noncommercial restriction is incompatible with the unrestricted OSEA distribution boundary. |
| ICGC Catalonia topobathymetry | Official CC BY 4.0 metadata documents a 1 m COG, ETRS89 and EGM08D595. The public COG endpoint returned 503 during the review, so no source bytes or digest were admitted. Retry the official endpoint; do not substitute rendered WMS pixels. |
| 2003 Gulf of Lions shapes | No coordinate reference system declaration or verified vertical datum was established for the available shapes. |
| Any other proprietary electronic chart, chart screenshot, web-map rendering, unknown-license data, or raw restricted survey | Access is not a license; conversion to polygons, lines, or a different format cannot cure a restriction. |

See [detailed source decisions](https://github.com/bareboat-necessities/osm-chart-tiles/blob/05b6af4ff13a4ae9d7c5ab6c8c390b363e9ee727/docs/hydro-rights.md) and [European source review](https://github.com/bareboat-necessities/osm-chart-tiles/blob/05b6af4ff13a4ae9d7c5ab6c8c390b363e9ee727/docs/europe-bathymetry.md). The list is not a legal opinion or a claim that source terms never change. Recheck upstream terms before adding or changing products. If the rights holder clarifies that the contextual display is not permitted, disable that source and regenerate the affected catalog.

## Enforcement

* A machine-readable registry pins source, edition, source URL, digest, bounds, datum, quality, allowed bands, license and restrictions; acquisition refuses digest drift.
* The generator clips to geographic chart ownership and BBN clips modeled geometries to mapped water. Voids are never filled with invented surveyed depths. The decoder separately checks source identity, datum, band and SHA.
* The public release validator rejects unreviewed source headers, local-only evaluations, changed survey attachments, invalid source footprints and missing provenance. Keep the original catalog with each set of packs; no local-only product is published.
* For any supplementary depth, the chart must remain visibly incompletely surveyed and explicitly not for navigation. Contours and colored depth ranges are contextual graphics, not official ENCs or route-clearance evidence.
* Source credit, license links, changed-data indication and the corresponding machine-readable database must accompany redistribution. This document supplements, not replaces, the actual license texts and notices.

## Netherlands · channel grid review

Only the following standalone raster products are in scope. Each dataset
record links to CC0 1.0. That dedication is the basis for redistribution
of modified raster derivatives. The warning is about intended use and does
not grant rights to the separate Inland ENC exchange sets or their partner
layers. Those sets remain excluded from publication. Preserve the RWS
non-navigation notice in the installed notices and the chart display.

| RWS record | Reviewed footprint | Vertical reference | File date |
|---|---|---|---|
| [West-Nederland Noord](https://www.nationaalgeoregister.nl/geonetwork/srv/api/records/1986875a-f58b-4511-8323-96881f456673/formatters/xml) | Amsterdam and North Sea Canal | NAP | 2026-12-19 |
| [IJmuiden](https://www.nationaalgeoregister.nl/geonetwork/srv/api/records/48259a21-983e-4f44-9f21-5fb7b89c0ebd/formatters/xml) | Sea approach | LAT | 2026-03-01 |
| [Zee en Delta Zuid](https://www.nationaalgeoregister.nl/geonetwork/srv/api/records/54adb0e3-a17f-41fc-b0aa-13df1896bcbc/formatters/xml) | Vlissingen window | NAP | 2026-12-19 |
| [Waddenzee](https://www.nationaalgeoregister.nl/geonetwork/srv/api/records/eafd7b8c-a60a-4721-b3c4-df7f37931cf6/formatters/xml) | Marsdiep window | NAP | 2026-12-18 |
| [Rotterdam](https://www.nationaalgeoregister.nl/geonetwork/srv/api/records/851dcb53-ff98-41cb-ab8d-0433e11f12b2/formatters/xml) | Sea approach window | LAT | 2026-03-02 |

File dates describe the server snapshots, not individual surveys. The
source grids are 1 m RD New elevations. The displayed model samples at
1/6000 degree, about 11 by 19 m. The shared Approach and Harbor supplement
contains no synthetic soundings. NAP and LAT stay distinct. The overlapping
Amsterdam and IJmuiden extents are partitioned at 4.53° E without blending.
This can leave unknown water where the assigned grid has gaps.

Set OSEA_ENABLE_NL_RWS_GRIDS=OFF to exclude acquisition and generation.
The registry pins whole TIFF bytes or a native projected window specified
as left, top, columns and rows. Window hashes cover uncompressed row-major
little-endian Float32 elevations including NoData. Verify RD New, pixel
alignment and size before hashing. An upstream change at the same URL
requires a new review before a clean build can use it. A restored cache
can reuse only the pinned edition. Never remove checksum checks to refresh.

Additional HIPP public 30 m SDTP models: SI1004, SI1012, SI1035, SI1031, SI1030, SI1023 and SI1048. Commonwealth of Australia (Australian Hydrographic Office), Geoscience Australia / AusSeabed. CC BY 4.0. Exact source links and hashes are in the registry. Not for navigation; retain the separate MSL reference and original valid footprints. The original high-resolution inputs and duplicate LAT/CSAR members are not redistributed.

Irish INFOMAR 10/25 m numerical windows: Contains Irish Public Sector Data (Geological Survey Ireland & Marine Institute) licensed under a Creative Commons Attribution 4.0 International (CC BY 4.0) licence. LAT reference, numeric samples from the official ImageServer, zero padding removed; not for navigation. Registry lists pinned sample hashes and exact exported lattices.

SHOM coastal topo-bathymetric grids: individual French data.gouv.fr records under Licence Ouverte 2.0, credit Shom and the named dataset; MSL/NM BAG elevation only (not PBMA or uncertainty). Exact package/member digests and title per registry. Contextual display, not navigation.

Additional NIED WholeJapan native windows: Yonaguni, Okinoerabu, Tokara, Daito, Ogasawara, Iwo, northern Hokkaido, Minamitorishima; existing CC BY 4.0 attribution and native unverified datum retained.

EMODnet HR composite products Kiel approach (BSH), Corinth Gulf (HCMR/HNODC), Venice Lagoon (Deltares): This data product was created by EMODnet (https://emodnet.ec.europa.eu/en/), and is owned by the EU and licensed under the Creative Commons Attribution 4.0 International (CC BY 4.0) license. Numeric NetCDF elevation only, SeaDataNet LAT; Venice is optical/model-derived. Contextual not-for-navigation display only. Exact package/member digests and product metadata links in registry.

December 2026 additional sources: 27 masked IMAS Australian EEZ composite native windows and six masked CSIRO Queensland estuary windows (CC BY 4.0), 12 GMRT numeric survey-mask windows in Australia, Europe and Japan (CC BY 4.0), and two JNCC/Cefas Bassurelle survey-grid members (OGL v3). IMAS and GMRT preserve unspecified native vertical references; CSIRO preserves AVWS and excludes interpolation/base-water/land classes; JNCC preserves documented local Chart Datum. Only reviewed valid pixels and contextual depth areas/contours are allowed; no synthesized soundings, navigational safety use or separate provider. See the generator's source-specific registry and installed OSEA-NOTICES.md for attribution and exclusions.
