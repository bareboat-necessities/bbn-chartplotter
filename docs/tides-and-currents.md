# NOAA CO-OPS predictions

Use this command to prepare a three-day window around New York Harbor.

```sh
chartplotter --download-tides --download-currents --hydro-provider noaa --hydro-region=-74.1,40.5,-73.9,40.8 --hydro-days 3
```

The region center selects nearby stations within 50 km. Each product tries up to four reference records. The catalog includes subordinate sites but continuous curves are requested only for reference stations. Use --prepare-tides or --prepare-currents with --offline to check for usable local predictions. A missing current product does not imply slack water. Up to 28 days can be requested. The hydro directory contains hydro.sqlite and checksummed binary series. A new catalogue is requested after seven days.

[Station metadata](https://api.tidesandcurrents.noaa.gov/mdapi/prod/) and [predictions](https://api.tidesandcurrents.noaa.gov/api/prod/) come from NOAA CO-OPS. This application retrieves data directly without bundling the source products. Times are UTC. Tide heights are metres relative to station MLLW. Tidal currents are predictions at the station bin and exclude non-tidal effects. These values are not observations. Do not infer local safe depth from a station.

Ctrl+T and Ctrl+C toggle station layers. Plain C retains the touch crosshair. Tap a marker to see a 24 or 48 hour prediction. Tap the curve to inspect a future UTC time across markers. Tap the bottom row to switch duration and X to return to now. Current graphs show speed magnitude, not signed flood and ebb. Arrows show the direction of flow.

The worker waits for visible chart transfers and gestures to settle. A nonzero online prefetch radius enables local preparation even with layers hidden. With zero prefetch, opening a layer or the information panel requests data. Offline mode only reads prepared products. The panel shows the nearest cached tide reference without proving channel connectivity. Current interpolation requires explicit connectivity evidence in hydro/prediction.hpp and is withheld when unavailable.

### Station details

NOAA high and low events take precedence over sampled extrema. Slack, flood and ebb times come from the NOAA max_slack product. They describe the major axis, so a reversing component can have slack while an across-channel velocity remains. The chart arrows use two-dimensional flow instead.

A recent observed water level appears separately from the prediction with the observation time, verification status and original NOAA flags. [NOAA describes the flag order](https://api.tidesandcurrents.noaa.gov/api/prod/responseHelp.html). Measurements older than 30 minutes are omitted. A missing observation does not invalidate a prediction.

Tap the prediction time to switch between UTC and station time for supported New York and California coastal stations with a system time zone database. Unresolved zones stay in UTC. Time zone transitions are loaded on the acquisition worker.
