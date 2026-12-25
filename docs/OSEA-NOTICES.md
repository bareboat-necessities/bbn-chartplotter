# OSEA 7 chart data

**Not for navigation.** Unofficial, incomplete community data for reference and evaluation. No warranty of accuracy, fitness, currency or completeness. Absence of a hazard or depth does not indicate safe water. Consult current official charts and notices. No agency or contributor endorses this product.

## Redistribution

Keep the matching catalog with the packs. Pass on these credits, the source links, modification history and license notices. The navigation warning describes suitability and adds no restriction to the open licenses. Software licenses do not relicense the data.

The adapted geographic database is available under the [Open Database License 1.0](https://opendatacommons.org/licenses/odbl/1-0/). © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright). Includes community seamarks from [OpenSeaMap](https://www.openseamap.org/) and coastline data from [OpenCPN OSMSHP 2024.4](https://github.com/chartcatalogs/shapefiles/releases/tag/2024.4). OSEA filters, simplifies, clips and encodes source features. Credit OpenStreetMap visibly on maps. When publicly using a derivative database or works produced from it, meet ODbL share-alike and machine-readable access requirements. Do not impose additional restrictions on the licensed database.

OSM extracts include [Geofabrik](https://download.geofabrik.de/) and [BBBike](https://download.bbbike.org/osm/bbbike/). Additional context comes from [Natural Earth](https://www.naturalearthdata.com/about/terms-of-use/) (public domain). NOAA NCEI [ETOPO 2022](https://doi.org/10.25921/fd45-gt74) may inform working previews only. It supplies no surveyed depths.

## Optional European contour packs

Independent of the ODbL geography. Mareike Keller, Jochen Mohrmann, Julian B Stauffer and Sophie Baban (2025), RV HEINCKE HE622 multibeam bathymetry, PANGAEA. [Tiefe Rinne, Helgoland, PANGAEA.972152](https://doi.org/10.1594/PANGAEA.972152) and [Sylt, PANGAEA.972153](https://doi.org/10.1594/PANGAEA.972153). Both are [Creative Commons Attribution 4.0 International](https://creativecommons.org/licenses/by/4.0/). Retain attribution, license and source links and indicate further changes.

OSEA derived one-metre contours from the June 2023 grids, negated elevation, transformed UTM 32N coordinates to WGS84, split at tile edges and grouped paths. These historical interpolated depths refer to mean sea level. Accuracy and subsequent seabed changes are unknown. They do not establish a safe depth or official chart datum.

## Pacific bathymetry

These independent evaluation layers are separate from the ODbL geography.
Do not use them for navigation or safety at sea. No endorsement is implied.
The grids were sampled on a common geographic lattice, clipped and converted
to contours and depth ranges. Elevations were negated where necessary.
No sampled pixel is a sounding. No conversion to a chart datum was made.

* Commonwealth of Australia (Geoscience Australia) 2026, [AusBathyTopo Australia 250 m](https://doi.org/10.26186/151280) and [AusBathyTopo Perth 30 m](https://doi.org/10.26186/151514), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Includes Australian Hydrographic Office material © Commonwealth of Australia 2009–2026, reproduced in the source compilations by permission. Both compilations use data collected by the [CSIRO Marine National Facility](https://ror.org/01mae9353). The Commonwealth gives no warranty of accuracy, completeness, currency or fitness for purpose. Retain the original dataset credits and source lists.
* N. Chikasada (2020), NIED, [Global tsunami Terrain Model](https://doi.org/10.17598/NIED.0021), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Includes Cabinet Office models and GEBCO 2019. The two arc-second lattice includes resampled, blended data.
* GEBCO Bathymetric Compilation Group 2026 (2026). [The GEBCO_2026 Grid, a continuous terrain model for oceans and land at 15 arc-second intervals](https://doi.org/10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa). Public domain. [Terms and disclaimer](https://www.gebco.net/data-products/gridded-bathymetry-data). Supplied as is, without warranty. GEBCO, IHO and IOC do not endorse this product.

## European depth derivatives

* © Kartverket, [50 m seabed terrain model](https://kartkatalog.geonorge.no/metadata/uuid/8896c751-f3e0-4e4c-86e2-7579cea1f111). Selected windows reprojected, masked, contoured and generalized.
* Syke, [Järvien ja jokien syvyysaineisto](https://www.syke.fi/en/environmental-data/downloadable-spatial-datasets), 2016. Selected inland isolines transformed, clipped and simplified.
* Contextual visualization only — EMODnet Bathymetry Consortium (2024), [European DTM](https://doi.org/10.12770/cf51df64-56f9-4a99-b1aa-36b8d7b743a1). Derived contours and areas from interpolated elevations. [Product metadata and use warning](https://erddap.emodnet.eu/erddap/info/bathymetry_dtm_2024/index.html).
* Mohrmann, J.; Kampmeier, M. (2021), [RV Littorina L13-20 research survey](https://doi.org/10.1594/PANGAEA.938628). Derived contours and areas from the reprojected TIFF.
* Soriano-González et al. (2026), SOCIB, [High-resolution coastal topobathymetries v1.0.0](https://doi.org/10.5281/zenodo.20379067). Latest reviewed slices, quality masking, resampling, derived contours and areas.

These inputs are credited under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Processing is by OSEA. No endorsement is implied. These derivatives are unsuitable for navigation or safety at sea. They never constitute complete survey coverage.

### Dutch channel grids

**Partially surveyed. Not for navigation.** Rijkswaterstaat states that these
standalone elevations must not be used as a means of navigation. They are not
maintained in accordance with Notices to Mariners. Do not infer safe passage,
depth under keel or current channel limits from the colors or lines.

[Source files and individual metadata](https://downloads.rijkswaterstaatdata.nl/bodemhoogte_1mtr/)
from Rijkswaterstaat, Netherlands, [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/).
Amsterdam, Vlissingen and the Marsdiep use NAP. The IJmuiden and Rotterdam
sea approaches use LAT. OSEA clips and resamples the grids and converts
elevations to supplementary depth contours and areas in the original datum.
Survey dates vary. Coverage edges are not physical steps in the seabed.
These are unofficial derivatives without endorsement by Rijkswaterstaat.

## German North Sea and Baltic Sea

Quelle: Bundesamt für Seeschifffahrt und Hydrographie

[North Sea and Baltic 50 m digital terrain models](https://gdi.bsh.de/en/feed/Elevation-Bathymetry.xml),
August 2026, under [Datenlizenz Deutschland – Namensnennung – Version 2.0](https://www.govdata.de/dl-de/by-2-0).
OSEA reprojected and clipped the grids and converted elevations to depth
contours and areas in metres relative to DHHN2016 (NHN). No chart datum
conversion. Surveys and digitised chart sources span 1985–2026.
Partially surveyed. For contextual display only. Not for navigation.

* [BSH Baltic Sea 10 m terrain model](https://gdi.bsh.de/de/metadata/Digital-Terain-Model-of-the-Baltic-Sea-10-m.xml), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), Quelle: Bundesamt für Seeschifffahrt und Hydrographie. OSEA clipped, masked, reprojected, resampled and negated the input to contextual contours and depth ranges. Data spans mixed 1981–2025 surveys and digitised charts; the native vertical reference is unverified. Not for navigation; no measured soundings.

* [Peterborough to Port Fairy multibeam survey (2018)](https://ecat.ga.gov.au/geonetwork/srv/api/records/03bd98e0-ea5f-4071-bb4a-d87ec9232d5e), Deakin University Marine Mapping Lab / Victorian Coastal Monitoring Program / Geoscience Australia, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Survey-derived 2 m modeled elevations referenced to MSL, clipped to the metadata footprint and resampled for OSEA. Not for navigation.
* [Victorian Coastal Nearshore Bathymetry 20 m](https://discover.data.vic.gov.au/dataset/victorian-coastal-nearshore-bathymetry-20m-resolution-dem-5m-contours), State of Victoria, Department of Energy, Environment and Climate Action / Future Coasts Program, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). LiDAR and a small Western Port multibeam area acquired November 2008–April 2009, processed to a 20 m coastal model. OSEA uses the pinned numeric grid, preserves missing cells and does not convert its unstated vertical reference. Historical, partially surveyed, not for navigation; no soundings.
* [CSIRO Queensland estuary topobathymetry](https://doi.org/10.25919/1xzm-pw88), Branson, Hally and Steven, CSIRO (2025), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). OSEA uses independently hashed bounded windows of the official 5 m DEM and quality-mask COGs for Brisbane/Moreton Bay, Gold Coast, Whitsundays, Mackay, Townsville and Cairns. Only negative pixels classified as LiDAR, multibeam, single-beam, intertidal model or modeled creek (flags 1–5) are retained. Unclassified interpolation, Geoscience Australia base-water coverage and land (flags 0, 6 and 7) are excluded. AVWS (EPSG:9458) is preserved without conversion. Modeled, partially surveyed, not for navigation; no soundings.
* [DGM Trave 2023](https://doi.org/10.48437/0bda38-efde51), Dr. Guntram Seiß, Bundesanstalt für Wasserbau, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Interpolated 1991–2023 surveys, referenced to DHHN92 (EPSG:5783). OSEA decimated the 1 m grid to original samples spaced 5 m, masked missing cells and derived contextual contour and depth-area geometry in the original datum. Not for navigation.

* [Sydney Harbour 2004](https://doi.org/10.26186/151176) and [1997](https://doi.org/10.26186/151174) bathymetry grids © Commonwealth of Australia (Geoscience Australia) 2026, CC BY 4.0. Historical survey-derived models, transformed by GA to EGM2008 and reprocessed in 2026. OSEA masks, clips, resamples and derives model geometry in metres, preserving EGM2008. Not for navigation.
* [NSW OEH multibeam bathymetry surveys](https://portal.aodn.org.au/search?uuid=60160b01-8ffc-45ce-a6f4-ee70ce391ec6), NSW Office of Environment and Heritage / HABMAP, distributed by the Australian Ocean Data Network under CC BY 4.0. OSEA uses only the pinned numeric Middle Harbour (2015), North Head, Northern Beaches North and South (2014), and Bouddi–Hawkesbury (2015) products. Original AHD is preserved. Sparse XYZ nodes and GeoTIFF validity holes remain missing; no interpolation or conventional sounding points are created. Historical, partially surveyed and not for navigation.
* NIED Whole Japan 2020, N. Chikasada, [DOI 10.17598/NIED.0021](https://doi.org/10.17598/NIED.0021), CC BY 4.0. OSEA selected verified native coordinate windows separately from the TwDB subsets, normalized row order and derived vector contours and areas. Contains mixed CAO and GEBCO 2019 inputs; source vertical datum unverified. Not for navigation.
* [Port Phillip drift algae](https://ecat.ga.gov.au/geonetwork/srv/api/records/812e35e0-850f-4f85-a5e1-9684c02aee2f), [2021 tie-lines (both transects)](https://ecat.ga.gov.au/geonetwork/srv/api/records/3eef52dc-fd4f-4c69-a81a-09668c514be8) and [Portsea Hole](https://ecat.ga.gov.au/geonetwork/srv/api/records/3521a658-a106-41ab-9053-90d3bdf5c793), © Deakin University 2025/2026, with University of Melbourne and Parks Victoria research respectively, CC BY 4.0. Historical EGM2008 survey DEMs.
* [Fremantle–Cockburn Sound](https://ecat.ga.gov.au/geonetwork/srv/api/records/dcd2f2ca-bf1e-4e57-b775-eee4195ac58f), © Commonwealth of Australia (Geoscience Australia) 2026, Coastal CRC, Brenda Brooke and Michele Spinoccia; [Rottnest and Fremantle to Hillarys](https://ecat.ga.gov.au/geonetwork/srv/api/records/588aaa7f-d8f5-49dd-b367-e771e7da7644), © Commonwealth of Australia (CSIRO) 2026, Ryan Downey, Michele Spinoccia and Geoscience Australia. CC BY 4.0. EGM2008 historical 2 m models, both Rottnest latitude tiles included.
* [Carnarvon Shelf bathymetry survey SOL4769](https://doi.org/10.4225/25/53D9AEBBCE1D3), © Commonwealth of Australia (Geoscience Australia), Michele Spinoccia and Zhi Huang, acquired aboard the Australian Institute of Marine Science RV *Solander*. CC BY 4.0. Six historical 3 m weighted grids derived from cleaned 2008 EM3002 multibeam observations off Ningaloo Reef and the Muiron Islands. The source applied WXTide32 corrections relative to MSL. OSEA uses only the six pinned COG members, preserves gaps and the source datum, and derives contextual contours and areas. No navigation or individual sounding records.
* [Northern Depths of the Great Barrier Reef (GA4866)](https://ecat.ga.gov.au/geonetwork/srv/api/records/55963a34-01ba-48e7-a011-f601a1452305), James Cook University, Robin Beaman, Mardi McNeil, Schmidt Ocean Institute and Geoscience Australia / AusSeabed, CC BY 4.0. 64 m MSL research track grid, not the protected regional compilation.
* [Moreton Bay approaches SI1021](https://ecat.ga.gov.au/geonetwork/srv/api/records/517bebf4-b382-4b89-bb18-ae19ff78c1d3), © Commonwealth of Australia (Australian Hydrographic Office) 2025, Fugro Australia; [Gulf St Vincent North SI1008](https://ecat.ga.gov.au/geonetwork/srv/api/records/ccff6791-6278-46d1-960d-71651381febc), © Commonwealth of Australia (Australian Hydrographic Office) 2023, Fugro Australia Marine. Both published by Geoscience Australia under CC BY 4.0 for the specified **public 30 m** MSL surfaces. No separately restricted original or CSAR member is included. OSEA uses only the pinned GeoTIFFs, masks land and absent pixels, clips and resamples into contextual derived contours and areas. No navigation or surveyed soundings for any of these datasets.
* [TrilaWatt: Topographie (2015–2021)](https://doi.org/10.48437/366eab-3640c8), Peter Milbradt and Diego Pineda, BAW, CC BY 4.0. Annual 10 m interpolated bathymetry/topography, Germany and Netherlands 2021 and Denmark 2020, DHHN2016 (EPSG:7837). OSEA uses the pinned topography GeoTIFFs, excludes non-finite pixels, derives contextual contours/areas and preserves the source vertical datum. Historical mobile sediment and tidal-flat morphology; not for navigation.
* [Complete Bathymetry Grid of Darwin Harbour](https://ecat.ga.gov.au/geonetwork/srv/api/records/13e25bed-e904-8e8d-e053-10a3070a2e6d): copyright Commonwealth of Australia (Geoscience Australia) 2012, *Complete Bathymetry Grid of Darwin Harbour from Various Surveys onboard the Matthew Flinders in 2010 and 2011*. Also acknowledge iXSurvey Australia, Justy Siwabessy, Darwin Port Corporation, NRETAS and AIMS. Current record CC BY 4.0; retain the original archive acknowledgement and conditions, no sublicensing of source material or misleading context. OSEA selects original 1 m MSL model samples on a 5 m lattice with gaps intact, then derives contextual depth geometry.
* [Shark Bay Satellite-derived bathymetry](https://ecat.ga.gov.au/geonetwork/srv/api/records/b007da9a-8cd0-44c0-96e9-c645a879d2e8), © The University of Western Australia 2023, Lebrec et al., Geoscience Australia / AusSeabed and Copernicus Sentinel-2, CC BY 4.0. 2017–2020 optical images modeled in 2021; the processing record documents EGM2008, despite the MSL filename. No precise vertical accuracy established. OSEA omits shallow 2 and 3 m levels, masks missing/land elevations and resamples.
* [Raine Island expedition GA4873](https://ecat.ga.gov.au/geonetwork/srv/api/records/f153e8a0-97c2-492f-8472-d8a1369647fa), James Cook University, Schmidt Ocean Institute (RV Falkor), Geoscience Australia and AusSeabed, CC BY 4.0. Twelve historical model members, 2–64 m delivered cells along 2021 Brisbane–Darwin research transit, including Raine Island and Pandora Entrance. EGM2008 documented in processing lineage; not an inference from MSL filenames. OSEA clips, masks, negates, resamples and derives vector geometry. None is a chart for navigation or an individual sounding survey.
* [AHO Reference Surfaces Hobart](https://ecat.ga.gov.au/geonetwork/srv/api/records/da5648c9-6847-45f1-83ed-9768a49a49ba) and [Rottnest](https://ecat.ga.gov.au/geonetwork/srv/api/records/fc6a30f8-81fc-406a-9b1d-e8e283bfb0f2), © Commonwealth of Australia (Australian Hydrographic Office) 2023, CC BY 4.0, GA/AusSeabed. Selected released 0.5/1 m MSL calibration-reference GeoTIFF members only. Hobart TIFFs embed ITRF2014/GRS80 UTM55S, Rottnest WGS84/UTM50S. OSEA resamples and derives contextual geometry, without vertical conversion. Tiny calibration sites, not whole harbor coverage; no navigation, original or individually measured soundings.

Additional public HIPP 30 m bathymetry: Commonwealth of Australia (Australian Hydrographic Office), Geoscience Australia / AusSeabed, SI1004, SI1012, SI1035, SI1031, SI1030, SI1023, SI1048, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Contextual derivatives only; not for navigation. Source records and exact member digests are listed in the bathymetry registry.

Irish INFOMAR: Contains Irish Public Sector Data (Geological Survey Ireland & Marine Institute) licensed under a [Creative Commons Attribution 4.0 International (CC BY 4.0) licence](https://creativecommons.org/licenses/by/4.0/). Numeric elevation derivatives, not for navigation.

SHOM French coastal topo-bathymetry: Shom, [Licence Ouverte 2.0](https://www.etalab.gouv.fr/licence-ouverte-open-licence/). Individual titles, edition and source links in the registry. Derived MSL elevation models only, not for navigation.

Selected EMODnet HR products: Kiel approach (BSH), Corinth Gulf (HCMR/HNODC), Venice Lagoon (Deltares). This data product was created by EMODnet (https://emodnet.ec.europa.eu/en/), and is owned by the EU and licensed under the Creative Commons Attribution 4.0 International (CC BY 4.0) license. Not for navigation or safety at sea. The individual metadata records and member digests are in the registry.

### Additional reviewed grids (December 2026)

* IMAS Australian EEZ bathymetry compilation: E. Flukes (2026), Institute for Marine and Antarctic Studies, University of Tasmania, NESP Marine and Coastal Hub, [DOI 10.25959/Y9VF-V723](https://doi.org/10.25959/Y9VF-V723), CC BY 4.0. Original nominal 10 m shallow, mesophotic and rariphotic composite; selected native windows restricted to the published sampled-source index (input resolution at most 30 m). Masked, clipped and generalized; mixed source dates, unknown/mixed vertical reference, no soundings, not for navigation.
* Global Multi-Resolution Topography (GMRT) synthesis, Ryan et al. (2009), [DOI 10.1029/2008GC002332](https://doi.org/10.1029/2008GC002332), [GMRT](https://www.gmrt.org/), CC BY 4.0. Selected numeric topo-mask windows; negative valid observations only, Japan offshore mask excludes depths shallower than 200 m. Unverified native vertical reference, contextual model, no soundings, not for navigation.
* JNCC/Cefas, [Processed multibeam data from Bassurelle Sandbanks cSAC/SCI](https://www.data.gov.uk/dataset/e4f61719-29a8-42cd-840e-c60c7f04c76b/processed-multibeam-data-from-bassurelle-sandbanks-csac-sci), Open Government Licence v3.0. 2013 processed 2 m survey grids, WGS84 UTM zone 31N; [survey report](https://data.jncc.gov.uk/data/dcb6e71c-90e8-4e27-9110-2d65d2c6113a/JNCC-Cefas-15-FINAL-WEB.pdf) identifies local Chart Datum. Clipped and generalized; no conversion to LAT or individual soundings; not for navigation.
