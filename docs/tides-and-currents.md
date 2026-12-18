# NOAA CO-OPS predictions

Use this command to prepare a three-day window around New York Harbor.

```sh
chartplotter --download-tides --download-currents --hydro-provider noaa --hydro-region=-74.1,40.5,-73.9,40.8 --hydro-days 3
```

The region center selects nearby stations within 50 km. Each product tries up to four reference records. The catalog includes subordinate sites but continuous curves are requested only for reference stations. Use --prepare-tides or --prepare-currents with --offline to check for usable local predictions. A missing current product does not imply slack water. Up to 28 days can be requested. The hydro directory contains hydro.sqlite and checksummed binary series. A new catalogue is requested after seven days.

[Station metadata](https://api.tidesandcurrents.noaa.gov/mdapi/prod/) and [predictions](https://api.tidesandcurrents.noaa.gov/api/prod/) come from NOAA CO-OPS. This application retrieves data directly without bundling the source products. Times are UTC. Tide heights are metres relative to station MLLW. Tidal currents are predictions at the station bin and exclude non-tidal effects. These values are not observations. Do not infer local safe depth from a station.
