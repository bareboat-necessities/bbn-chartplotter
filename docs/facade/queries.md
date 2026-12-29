# Inspection and environmental data

Build with feature database support to enable Queries. Choose storage.cacheDirectory and optionally storage.featureDatabase. The engine opens a read-only handle on first use and reuses it. Use an already prepared feature database. Rendering is unnecessary for geographic queries. Screen picking requires a successful presentation.

pick returns the chart plane and feature identities for the last presented scene, including a generation lease for immutable lookup. Keep that identity while reading the feature, then release it to allow retired cache generations to be collected. feature returns source identifiers, class, attributes, associations and WKB in the dataset CRS. Supporting text for picked records is restricted to the pinned generation. search uses the existing indexed text and extent filters. featuresWithin and featuresAlongRoute use geographic geometry. Pass a corridor radius in metres for a buffered route.

findObjects answers what people ask for: the nearest objects of some classes, a name, or both. It looks through the feature database and every installed pack, with all their shards, and lists an object once even if several charts show it. A kind can narrow a class to values of one attribute. Names match by the beginning of each word, in any order. A whole name comes first, then the nearest. FoundObject has the distance and true bearing to the nearest part of the object, the light as charts write it and the charted attributes. The attributes keep the units of the chart. clearanceMeters and depthMeters are converted, and empty if the chart gives no value or no known unit. more tells that the limit left something out, incomplete that a pack could not be read. It fails with unavailable if there are no charts at all. Call it on a worker, and stop it through its token when the question changes.

```cpp
chart_api::chart::ObjectRequest request;
request.kinds = {{"HarbourFacility", "categoryOfHarbourFacility", {"5"}}, {"AnchorageArea"}};
request.near = {42.35, -71.04};
request.radiusMeters = 10 * 1852;
auto found = engine.queries().findObjects(request);
```

Read Observations.coverage, gaps and complete in addition to features. A partial or truncated result is not a complete survey. Depth evidence retains its original units, vertical datum, source attribute and uncertainty. An empty optional is unknown. Never infer safe water from missing records. A modeled OSEA feature can remain inspectable but does not contribute charted evidence. No interpolation of safe depth is performed.

For nearestLand, depthAt, coverageAt, route and environmental jobs, call the synchronous method on a worker or use async. For example the following operation owns its result after dispatch.

```cpp
auto task = engine.queries().async<chart_api::chart::Observations>(
    [position](const auto& q, std::stop_token stop) {
        return q.depthAt(position, 250, stop);
    });
```

Retain the returned QueryTask. Its operation supports progress, cancellation and completion checks. result returns shared immutable data or an error. Capture inputs by value. The callback executes on an engine worker and should honor the stop token. QueryCompleted and QueryFailed carry the corresponding operation. The owner also receives the general operation event.

Station searches cover a 50 km radius. tideAt and currentAt return station data for the selected provider, subject to its existing coverage, date range, prediction and subordinate-station limits. Times are UTC. Tide heights are metres relative to the station datum. Current components are east and north in m/s. Direction is the true direction of flow and is absent at slack water. atTime and the next extrema are optional. A nearby station is a reference, with no guarantee that a water path connects the station to the supplied position. The context worker separately checks connectivity where possible. Set network.offline for cache-only operation.
