# Hydrographic providers

NOAA CO-OPS is the default. See [preparation and interpretation](tides-and-currents.md).

## Canadian inventory

Use `--download-tides --hydro-provider canada --hydro-region=-63.7,44.5,-63.4,44.8` to index the Canadian station inventory. Use --offline to list nearby cached records. Contains information licensed under the Open Government Licence — Canada. [Fisheries and Oceans Canada station inventory](https://open.canada.ca/data/en/dataset/87b08750-4180-4d31-9414-a9470eba9b42). This inventory gives locations only. The [separate CHS service agreement](https://www.tides.gc.ca/en/licence-agreement) prohibits use for navigation and restricts derivative products. The application does not download IWLS predictions.

## Local XTide water levels

Configure with `-DBBN_TCD=ON` and install libtcd development files to support a trusted local TCD database. The [XTide distribution](https://flaterco.com/xtide/files.html) lists the free NOAA harmonics archive. Check the terms of each dataset before importing. No harmonic files are bundled.

```sh
chartplotter --offline --prepare-tides --hydro-provider xtide --hydro-tcd /path/to/harmonics.tcd --hydro-region=-74.04,40.66,-73.98,40.74
```

Use --hydro-provider xtide when viewing the cached predictions. Only reference stations with MLLW datum and metric or feet heights are used. Constituents are summed using their annual node factors, Greenwich equilibrium arguments, epochs and the station standard-time meridian. The local zone for displaying civil time is a separate concept. Missing annual factors stop calculation. Re-run preparation when changing the dataset or prediction window. No subordinate corrections, hydraulic current synthesis or year-boundary blending are applied.
