# Engine options

Use Options::defaults() or an EngineOptions value. Coordinates are geographic degrees, with latitude first in GeoPosition and west, south, east, north in GeoBounds. A west value greater than east can cross the date line. Depth settings are metres. Times use UTC.

```cpp
auto& options = engine->options();
auto settings = options.snapshot();
settings.network.offline = true;
settings.portrayal.depthShades = chart_api::chart::DepthShades::four;
auto changes = options.preview(settings);
if (changes) {
    auto applied = options.apply(std::move(settings));
    if (!applied) throw std::runtime_error(applied.error().message);
}
```

validate and preview leave live state unchanged. apply validates and replaces a whole snapshot. Concurrent whole replacements use the last committed value. For a single domain use get(&EngineOptions::network) and set(&EngineOptions::network, value) to preserve changes to other domains. reset applies defaults. A no-op produces an empty change list and no event. Successful changes return affected field IDs with individual impacts, from immediate through restartRequired. Hosts can inspect descriptors for types, current and default values, ranges, units, choices, availability and dependencies. A monostate means unspecified. Numeric enum values follow declaration order except depth shades (2 or 4) and sample count (0, 1, 2 or 4).

Zero selects platform sizing for chartCacheMiB, preparationMiB, managedCpuMiB and gpuMemoryMiB. The GPU cache (gpuCacheMiB) defaults to 128 MiB and accepts 8–2048 MiB. Four feature shards are the creation default. Existing caches keep their routing configuration. Offline prohibits networking. Packs-only disables chart networking while permitting the pack manager and IHO catalogue. Automatic regional selection follows local inputs and explicit provider choices in the CLI. The CLI keeps absent native portrayal overrides unset so that existing catalogue settings remain authoritative.
