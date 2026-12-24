# Tides and currents

## Offline harmonic data

With the [tides-currents pack](packs.md#offline-tides-and-currents) installed, the default NOAA selection can use nearby harmonic stations without a network connection. Chartplotter calculates predictions on demand from the installed SQLite database. It needs no separate TCD file or libtcd installation for this path. Use Ctrl+T for tides and Ctrl+C for currents.

Water levels require the Mean Lower Low Water datum. Reference current stations without both flow directions can supply events only. Subordinate stations use time and value corrections at individual extrema. A missing slack offset leaves that event unavailable. Check the station and depth bin before comparing locations. These predictions exclude weather effects and live observations. For evaluation only. Do not use for navigation.

## NOAA CO-OPS predictions

Without a usable installed model, this command requests a three-day window around New York Harbor.

```sh
chartplotter --download-tides --download-currents --hydro-provider noaa --hydro-region=-74.1,40.5,-73.9,40.8 --hydro-days 3
```

The region center selects nearby stations within 50 km. Each product tries up to four reference records. Continuous curves are requested only for reference stations. When multiple current bins are available at one site, preparation prefers the shallowest known bin and reserves room for independent sites. Use --prepare-tides or --prepare-currents with --offline to check for usable local predictions. A missing current product does not imply slack water. Up to 28 days can be requested. The hydro directory contains hydro.sqlite and checksummed binary series. A new catalogue is requested after seven days.

[Station metadata](https://api.tidesandcurrents.noaa.gov/mdapi/prod/) and [predictions](https://api.tidesandcurrents.noaa.gov/api/prod/) come from NOAA CO-OPS. This application retrieves data directly without bundling the source products. Times are UTC. Tide heights are relative to station MLLW. They are stored in metres and shown in the selected sounding unit. Press `U` to cycle metres, feet and fathoms, or start with `--sounding-units`. Station depths follow the same unit. Tidal currents are predictions at the station bin and exclude non-tidal effects. These values are not observations. Do not infer local safe depth from a station.

Ctrl+T and Ctrl+C toggle station layers. Both start hidden. **Tide stations** and **Current stations** in Layers do the same. Plain C retains the touch crosshair. Tap a marker to see a 24 or 48 hour prediction. Tap the curve to inspect a future UTC time across markers. Tap the bottom row to switch duration and X to return to now. Current graphs show speed magnitude, not signed flood and ebb. Arrows show the direction of flow.

The worker waits for visible chart transfers and gestures to settle. It does not wait for chart read-ahead. Once started, it continues until the view moves to another area. Tides appear before currents finish. Online, a failed or empty result is retried after two minutes. A nonzero online prefetch radius enables local preparation even with layers hidden. With zero prefetch, opening a layer or the information panel requests data. Offline mode only reads prepared products. The panel ranks prepared tide references and excludes known barriers. A straight path cannot prove channel connectivity. Current interpolation requires explicit connectivity evidence in hydro/prediction.hpp and is withheld when unavailable.

### Station details

NOAA high and low events take precedence over sampled extrema. Slack, flood and ebb times come from the NOAA max_slack product. They describe the major axis, so a reversing component can have slack while an across-channel velocity remains. The chart arrows use two-dimensional flow instead.

A recent observed water level appears separately from the prediction with the observation time, verification status and original NOAA flags. [NOAA describes the flag order](https://api.tidesandcurrents.noaa.gov/api/prod/responseHelp.html). Measurements older than 30 minutes are omitted. A missing observation does not invalidate a prediction.

Tap the prediction time to switch between UTC and station time for supported New York and California coastal stations with a system time zone database. Unresolved zones stay in UTC. Time zone transitions are loaded on the acquisition worker.

### Subordinate station events

In addition to the continuous references, preparation tries up to two nearby subordinate sites per product. These use NOAA's own station-specific [high and low water or maximum and slack current predictions](https://api.tidesandcurrents.noaa.gov/api/prod/). T or C followed by a time in Z (UTC) marks the next event. Tap for the upcoming schedule. Flood and ebb values are magnitudes along the major axis. Distance in the station panel is measured from the viewport center.

The API represents these records as `Kind::events` with a possibly empty sample vector. Use `nextEvent` for the next event strictly after the requested UTC time. There is no instantaneous speed, direction or height between events. A site with expired events is omitted on offline reopen. The download count reports new continuous files only.
