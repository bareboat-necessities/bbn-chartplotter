# Hydrographic providers

NOAA CO-OPS is the default. See [preparation and interpretation](tides-and-currents.md).

## Canadian inventory

Use `--download-tides --hydro-provider canada --hydro-region=-63.7,44.5,-63.4,44.8` to index the Canadian station inventory. Use --offline to list nearby cached records. Contains information licensed under the Open Government Licence — Canada. [Fisheries and Oceans Canada station inventory](https://open.canada.ca/data/en/dataset/87b08750-4180-4d31-9414-a9470eba9b42). This inventory gives locations only. The [separate CHS service agreement](https://www.tides.gc.ca/en/licence-agreement) prohibits use for navigation and restricts derivative products. The application does not download IWLS predictions.

## Local XTide water levels

Configure with `-DCHART_API_TCD=ON` and install libtcd development files to support a trusted local TCD database. The [XTide distribution](https://flaterco.com/xtide/files.html) lists the free NOAA harmonics archive. Check the terms of each dataset before importing. No harmonic files are bundled.

```sh
chartplotter --offline --prepare-tides --hydro-provider xtide --hydro-tcd /path/to/harmonics.tcd --hydro-region=-74.04,40.66,-73.98,40.74
```

Use --hydro-provider xtide when viewing the cached predictions. Only reference stations with MLLW datum and metric or feet heights are used. Constituents are summed using their annual node factors, Greenwich equilibrium arguments, epochs and the station standard-time meridian. The local zone for displaying civil time is a separate concept. Missing annual factors stop calculation. Re-run preparation when changing the dataset or prediction window. No subordinate corrections, hydraulic current synthesis or year-boundary blending are applied.

## Norwegian tide predictions

```sh
chartplotter --download-tides --hydro-provider norway --hydro-region=5.30,60.38,5.34,60.42
chartplotter --offline --hydro-provider norway --view=5.30,60.38,5.34,60.42
```

Press Ctrl+T for permanent gauges. Data from [Norwegian Mapping Authority, Hydrographic Service](https://vannstand.kartverket.no/tideapi_en.html), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). BBN filters the catalogue, converts centimetres to metres above local chart datum (CD), interpolates ten-minute predictions and estimates extrema. The catalogue refresh interval is seven days. The time display can use Europe/Oslo. No zone adjustment or local current model is applied. Preserve attribution and identify modifications when sharing adapted data.

## Other sources reviewed

These are research leads. None is downloaded by the application. A public forecast page alone establishes neither bulk access nor redistribution rights.

| Source | Coverage, product and outstanding constraints |
|---|---|
| [Rijkswaterstaat](https://www.rijkswaterstaat.nl/water/waterdata/getij) | Dutch astronomical predictions and extrema. Verify Waterinfo service terms, rate limits, station identifiers and NAP conversions before automated acquisition. |
| [BSH](https://gezeiten.bsh.de/) | German predictions. Digital usage terms and possible provision fees need product-specific review. |
| [Shom](https://services.data.shom.fr/support/en/services/spm) | French port predictions and extrema. Access to the calculation service does not establish a redistribution licence. |
| [UKHO Discovery](https://www.api.gov.uk/ukho/uk-tidal-api-discovery/) | UK catalogue lists 607 stations and seven days of events on a one-year subscription. Check subscription, storage and onward use conditions. |
| [JMA](https://www.data.jma.go.jp/hakodate-c/sea/tide-info.html) | Japanese astronomical predictions and observed levels. [Public data terms](https://www.jma.go.jp/jma/kishou/info/coment.html) require source credit. Verify individual notices, chart datum and automation rights. |
| [Australian Bureau of Meteorology](https://www.bom.gov.au/oceanography/projects/ntc/Tidal_Information_Conditions_of_Use.pdf) | Tide-specific Commonwealth copyright acknowledgement and disclaimer apply. No bulk mirroring assumed. |
| [Copernicus North West Shelf](https://data.marine.copernicus.eu/product/NWSHELF_ANALYSISFORECAST_PHY_004_013/description) | Regional model includes tides. Keep distinct from [global Ekman and geostrophic currents](https://data.marine.copernicus.eu/product/MULTIOBS_GLO_PHY_MYNRT_015_003/description). Check masks, vertical levels, validity, product licence and [citation](https://help.marine.copernicus.eu/en/articles/4444611-citing-copernicus-marine-products-and-services) before regional subsetting. |
| [FES2022](https://www.aviso.altimetry.fr/en/data/data-access/fileadmin/documents/data/License_Aviso.pdf) | Global harmonics. The AVISO licence limits use of the current fields to noncommercial purposes under its standard terms. Separate commercial terms preclude unconditional bundling. |
