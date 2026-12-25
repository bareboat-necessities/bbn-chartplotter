# Chart provider access and validation

Access and payload checks were performed on December 10, 2026.

## United States USACE Inland ENC

IENCCloud's Inland ENC 2.4 XML listed 109 cells. Its coverage rectangles,
combined edition/update and posted dates are discovery metadata. The chart
itself supplies compilation scale, original usage and reference levels. A
representative Allegheny ZIP supplied edition 22, updates through 16, supporting
TXT and JPEG files, and a separate exchange-set catalog. The human-readable page
also exposes checksums. The checksum listed there for the sampled Allegheny ZIP
disagreed with its actual bytes, so acquisition uses the catalog's edition and
update together with exchange-set validation and a content fingerprint.
[USACE downloads](https://ienccloud.us/ienc_s57.html) · [XML catalog](https://ienccloud.us/ienc/products/catalog/IENCU37ProductsCatalog.xml)

Inland products with missing or unsupported feature rules report incomplete
query coverage. GDAL 3.10.3 leaves some Inland objects in a generic layer and
omits attributes from its older dictionaries. The index preserves the available
raw fields and object codes. A fresh cache directory will rebuild old local
Inland imports with the current interpretation.

## S-101 charts

BBN has no online S-101 provider. It opens local files and S-100 exchange sets, as the [user guide](user-guide.md#s-101-charts) describes. Encryption and the signatures of S-100 Part 15 are not supported.

The IHO publishes [test datasets](https://github.com/iho-ohi/S-101-Test-Datasets) and eight dense French charts in its [S-101 repository](https://github.com/iho-ohi/S-101-Documentation-and-FC). Neither repository had a licence file when checked in December 2026, so BBN does not redistribute their charts. They are test data and not for navigation.

## Germany ELWIS Inland ENC

ELWIS supplies official Inland ECDIS 2.4 chart packages by waterway under GeoNutzV. A live Atom feed listed 42 packages. Its entry links returned ZIPs and its identifiers described the waterway, package release date, and river chainage. The feed supplies no geographic footprint or cell inventory. [Product information](https://www.elwis.de/DE/Service/Inland-ENC-der-WSV/Inland-ENC-der-WSV-node.html) · [Atom feed](https://www.elwis.de/DE/dynamisch/IENC/enc-dateien/ienc_feed.xml) · [GeoNutzV](https://www.elwis.de/DE/Service/Inland-ENC-der-WSV/GeoNutzV/GeoNutzV-node.html)

The application ships a small discovery index for the 479 distinct base cells in those packages. It contains publisher catalog envelopes and base-cell release metadata. The base members matched the exchange-set inventories and the publisher's member CRCs matched the ZIP directories. DSID agency codes identify WSV, the Federal Maritime and Hydrographic Agency, and the Hamburg Port Authority. For a newer package, the stored envelopes identify where to look and the installed chart supplies the actual release fields and coverage. New waterways and unseeded cells require a refreshed footprint index. [IHO producer codes](https://registry.iho.int/producercode/ProducerCode.pdf)

To refresh the checked-in metadata, save the Atom feed and its corresponding official waterway ZIPs. Name each ZIP after the basename in its Atom entry ID. Run `python3 tools/update_elwis_coverage.py feed.xml /path/to/packages > elwis_coverage.inc` and review the resulting metadata before replacing `src/downloader/elwis_coverage.inc`. The tool reads existing local files and emits no chart binaries.

## EuRIS Inland ENC

The EuRIS IENC API exposes an unpaginated `GET /AWFIENC/api/IENC/GetIENCOverviewList` and per-record endpoints for detail, map files, and ZIP downloads. The trial returned 1,395 overview records, approximately 1.04 MB of JSON or 1.46 MB of XML. A detail response included an Inland ENC 2.4 product identifier, compilation scale, bounding box, edition, and update. A representative `DownloadIENCMap?mapID=…` response contained one `.000` base cell. [EuRIS IENC API definition](https://www.eurisportal.eu/swagger/docs/IENC_v1)

The overview lacks spatial bounds and producer identity. The detail's country list describes the area covered. Producer identity for overlap and cross-delivery matching must be confirmed from agency evidence such as the cell's DSID record. Automatic discovery needs a bounded, durable detail index or a supported bulk spatial index so a viewport request does not trigger a request for every record.

The EuRIS trial ZIP and the ELWIS Lahn package contained byte-identical editions of `1W7LA130.000` (producer code 7984, edition 4, update 0). Their ZIP member paths and additional files differed, so package names and ZIP hashes cannot establish equivalence.

EuRIS requires authentication and service attribution for permanent third-party integration. It recommends personal access tokens, which users create in their account with an expiry of up to one year, and also supports OAuth. The API documents bearer authorization for per-cell metadata and downloads. Trial responses were verified without credentials. Authenticated production calls, responses to expired credentials, and national product terms still need verification before enabling automatic downloads. [EuRIS API access and attribution](https://www.eurisportal.eu/content/about/api)

## Brazil and Peru raster charts

Brazil's DHN/CHM offers free BSB/KAP archives, with a file-generation date and latest applicable permanent notice in separate catalog columns. The catalog prohibits commercial reproduction, compilation, and derivation and identifies its GeoTIFFs as academic products unsuitable for navigation. The national product description directs marine ENC users to licensed IC-ENC distribution and specifies use of updated paper charts alongside the raster product. The Inland ENC catalog contains temporary test prototypes. [Raster catalog](https://www.marinha.mil.br/chm/dados-do-segnav/cartas-raster) · [Product description](https://www.marinha.mil.br/chm/dados-do-segnav-cartas-nauticas) · [Inland ENC catalog](https://www.marinha.mil.br/chm/dados-do-segnav/cartas-ienc)

The Brazil provider uses the [OpenCPN Brasil RNC snapshot of November 13, 2025](https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13). Its built-in index contains the KAP footprints and scales. Chart discovery, manual refresh and radius downloads bypass the CHM web catalog and ZIP endpoints. The plotter preserves installed editions and can read individual archives already in the cache. For chart numbers outside the snapshot, retained coverage hints apply only when the corresponding ZIP is on disk. Use `--chart-cell brasil:NUMBER` to open an unindexed ZIP by number. Its KAPs supply the exact coverage on installation. The interactive viewer can request individual XZ blocks from that archive using byte ranges. The plotter verifies each compressed block or full archive against its pinned SHA-256 and checks every extracted member against the sheet index. The optional developer comparison tool queries the [CHM WMS](https://idem.marinha.mil.br/geoserver/carta_nautica/wms?service=WMS&request=GetCapabilities) separately for reference imagery.

The DIHIDRONAV raster page lists 14 packages and prohibits commercial reproduction, compilation and transactions. Its table supplies chart numbers and names. The Puerto del Callao sample was verified as RAR5 and contained `PE_2235.BSB` and `PE_223501.KAP`. The KAP is 13,916 × 9,591 pixels, in WGS84/Mercator at 1:15,000. The BSB records edition 4 dated February 19, 2021 and a separate Notice to Mariners date of October 6, 2026. The public table lacks coverage, scale, and publication dates, and an HTTP check alone cannot establish chart freshness. Peru distributes vector ENCs via IC-ENC internationally and national acquisition procedures domestically. [Raster catalog](https://www.dhn.mil.pe/portal/cartas-raster) · [Puerto del Callao archive](https://www.dhn.mil.pe/Archivos/cartografia/cartas_raster/cartas/BSB_2235.rar) · [ENC distribution](https://www.dhn.mil.pe/portal/cartografia) · [ENC sales](https://www.dhn.mil.pe/portal/venta-cartas-electronicas)

The Peru index contains 104 verified sheets. DIHIDRONAV supplies ten coastal charts and port plans 4151 and 5231. [SEHINAV](https://www.dhn.mil.pe/sehinav/index.php?seccion=carta_bsb) supplies 25 Amazon sheets at 1:75,000 and 67 Ucayali sheets at 1:50,000. BBN uses each KAP's WGS 84 envelope and scale for discovery and the actual panel cutline for rendering. A cached DIHIDRONAV 4101 bundle covers the same Amazon series and is counted only once. Chart 5371 returned HTTP 404 on December 16, 2026 and has no verified footprint.

[SEHINAV's conditions](https://www.dhn.mil.pe/sehinav/index.php?seccion=carta_raster) limit these river rasters to reference use. They do not replace official paper charts. SEHINAV prohibits commercial reproduction, compilation or sale of the charts in whole or in part.

The two comparison cases, Puerto del Callao and Bahía Ancón, use live DIHIDRONAV downloads and independent GDAL references. Their comparison manifest distinguishes publisher dates from local retrieval time.

The plotter validates ZIP or RAR members and publishes immutable raster generations. It retains transparent cutlines in geographically fixed tiles at several zoom levels and caches them asynchronously. Previously visible tiles still overlapping the viewport stay visible while a replacement prepares. The importer accepts WGS84 KAPs. Unsupported horizontal datums are reported before publication. Vector object inspection, depth queries, and ENC relief constraints require vector data.

Use the [raster comparison tool](../tools/compare_raster_portrayal.py) for local review of both publisher products. The chart catalogs reserve publisher rights, and the public downloads carry product-specific commercial reuse restrictions. Comparison images and chart packages are kept out of the public repository and release assets.

## CM93 version 2 files

CM93 version 2 was a commercial product of C-MAP and is no longer updated. BBN neither offers nor downloads it. `--import-cm93` reads files that the user already has, and the terms under which the user received them continue to apply. The importer stores the cells only in the local cache. They are not part of chart packs. The tests write their own cells and contain no C-MAP data. [Import instructions](user-guide.md#cm93-files)

The format is not published. The reader relies on the findings of OpenCPN. See the [credits](../src/legacy_cm93v2/NOTICE.md).

## New Zealand LINZ ENC

The NZ ENC Service provides official S-57 charts protected by IHO S-63 at no cost to registered subscribers. Registration requires the navigation system's manufacturer-issued S-63 UserPermit. The user subscribes to regional packs and retrieves matching cell permits through the signed-in account. LINZ issues six-monthly base collections and fortnightly cumulative updates against the current base. The service guide specifies twelve-month subscriptions and explains how expired permits prevent installation of updates. [NZ ENC Service](https://www.linz.govt.nz/products-services/charts/nz-enc-service) · [Registration](https://encservice.linz.govt.nz/registration) · [Downloads](https://encservice.linz.govt.nz/download) · [Service guide](https://encservice.linz.govt.nz/about)

BBN has no authorized S-63 component configured. The IHO scheme provides OEM test credentials and separately issues production OEM credentials. OpenCPN's `OCPNsenc` helper has a closed-source binary with redistribution permission, and o-charts limits use of its S-63 permits to OpenCPN. Teledyne SevenCs EC2007 supports S-63 and native C/C++ on Linux. Its arm64 availability, access to validated chart records, and license for use with BBN's existing engine still need confirmation. [IHO scheme](https://iho.int/en/data-protection-s-100/s-57) · [OpenCPN helper](https://github.com/bdbcat/s63_pi) · [o-charts permit conditions](https://o-charts.org/manuals/s63_conditions.php?lng=en) · [EC2007](https://www.sevencs.com/products/maritime-sdk/ec2007-ecdis-kernel)

A production integration needs a permitted component that checks publisher authenticity, supports BBN-specific permits, and preserves the provider's requirements through offline storage, expiry, replacements, and withdrawal. The LINZ user license restricts sharing and adaptation. Confirm the permitted scope of decoded caches with LINZ before persisting them. The service documentation was verified, while a permitted exchange-set installation was unavailable for testing. [LINZ user license](https://www.encservice.linz.govt.nz/terms-and-conditions)

LINZ offers unencrypted S-57 through licensed distribution partners, including royalty-based direct access. LINZ withdrew NZMariner on December 8, 2023. LINZ Data Service chart GeoTIFF and vector updates have been paused since May 2024, and LINZ identifies those products as unsuitable for navigation. [Distribution](https://www.linz.govt.nz/products-services/charts/where-find-charts) · [NZMariner withdrawal](https://www.linz.govt.nz/news/2023-10/nzmariner-be-withdrawn-users-encouraged-adopt-nz-enc-service-navigation-purposes) · [LINZ Data Service](https://www.linz.govt.nz/products-services/data/types-linz-data/hydrographic-data)

## Norway Kartverket

Kartverket distributes official Norwegian ENCs and requires an agreement via PRIMAR for chartplotter S-57 distribution. Its separate Sjøkart Dybdedata WFS is a supplemental, non-navigation product licensed under CC BY 4.0. Attribute Kartverket when using it. The WFS publishes saltwater depths in metres down from Norwegian chart zero (EPSG:9672) and references coastline and skerries to mean high water. Kartverket documents regional differences between chart zero and LAT. [Official ENCs](https://www.kartverket.no/en/at-sea/nautical-charts/elektroniske-sjokart-enc) · [Chartplotter distribution](https://www.kartverket.no/en/at-sea/nautical-charts/electronic-chart-data-for-chartplotters) · [WFS metadata](https://data.norge.no/en/data-services/df6a0e9b-6363-39cd-a86a-81f574267c9f/sjokart-dybdedata-wfs) · [Chart datum](https://www.kartverket.no/til-sjos/efs/generell-info-til-efs)

Live WFS 2.0 `GetFeature` requests near Bergen returned GML depth points, contours, and CATZOC polygons at `https://wfs.geonorge.no/skwms1/wfs.dybdedata`. An explicit EPSG:4326 query returned latitude-longitude coordinates. The server rejected GeoJSON and CRS84. A roughly 0.03° by 0.028° BBOX reported 1,783 depth points, 625 contours, and eight quality polygons using `resultType=hits`. The server returned actual features when asked for a count of three, while reporting `numberReturned=0`, and declares that it lacks result paging. Contours may extend outside the BBOX. Any importer needs bounded requests, byte and feature limits, spatial clipping, and response validation before using these observations.

The separate 50 m seabed DTM WCS returned 64 × 64 EPSG:3857 GeoTIFF samples near Bergen and Oslo. GDAL found one Float32 band, negative depths and a zero NoData marker, with no vertical CRS in the file. The DTM specification gives chart zero near shore and mean water offshore. Relief integration would need an unambiguous reference for each input tile. [WCS dataset](https://data.norge.no/en/datasets/71f17c0c-f3f7-33d5-ae82-68dfe913a246/dybdedata-terrengmodeller-50-meters-grid) · [DTM specification](https://register.geonorge.no/data/documents/Produktspesifikasjoner_Sj%C3%B8%20terrengmodeller_v2_produktspesifikasjon-kartverket-sjoterreng-20180604_.pdf)

Kartverket relief remains disabled. The vector WFS would need a bounded adapter that preserves its water mask and survey quality, yields to the authoritative ENC, and supplies chart-zero elevations to the existing relief pipeline. Kartverket separation grids link chart zero to ETRS89 ellipsoidal heights. The existing relief model still needs a validated conversion into the selected relief frame, with uncovered or incompatible areas left out. [PROJ separation grids](https://cdn.proj.org/no_kv_README.txt)
