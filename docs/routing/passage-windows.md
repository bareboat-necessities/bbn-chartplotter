# Departure and arrival windows

For one interval the latest start is the interval end minus the passage
duration and arrivalUncertainty. For geographic forecasts compute the
latest full-route departure allowed by each leg, subtracting elapsed
voyage time to the leg exit and the same upper bound on lateness. Take
the earliest of those limits. A negative uncertainty is invalid.

```cpp
request.departure = startUtc;
request.environment = forecast;
request.accountForTides = true;
request.departureSamples = 12;
request.departureStep = std::chrono::minutes(20);
request.arrivalUncertainty = std::chrono::minutes(5);
auto windows = engine->routing().findDepartureWindows(request).waitForResult();
if (windows && windows.value()->hasValidatedRoute()) {
    for (const auto &candidate : windows.value()->candidates) {
        auto window = candidate.passageWindow();
        // Inspect limitingLegs and the earliest and latest departure.
    }
}
```

With multiple samples the engine checks the requested waypoints using
local evidence at up to 24 independent departure times. A failed sample
does not preclude a later passage. It skips windows contained in an earlier
one. It never certifies the gaps between samples. A narrow opportunity can
be missed. A single sample uses ordinary routing including spatial alternatives.
An explicit vector of intervals is also supported for region-wide data.

The reported transit allowance includes operational delay, which need not
be idle waiting time. The arrival estimate applies to the tested departure.
Use validateRemaining with the current position and time after a delay.

`expectedWaiting` is the sum of [scheduled stops](environmental-routing.md#scheduled-waiting).
The total duration includes both this waiting time and the separate transit
allowance. A holding authorization also caps the latest departure.
