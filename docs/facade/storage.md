# Storage and preparation

Configure cacheDirectory, packDirectory, featureDatabase and catalogue through EngineOptions.storage before creating the engine. Empty packDirectory uses the packs directory inside the cache. Separate roots isolate installations. Avoid competing writers to the same cache. An engine retains a registry for its installed revisions and propagates it to its loaders and workers. The reader accepts [Pack v5](../packs.md#pack-compatibility). Keep the registry and all files for each installed revision together.

## Discover, preview and install

Call storage().availablePacks(), installedPacks(), packInfo(id) or checkForUpdates(). A successful submission returns a PackTask. Retain the task and use its operation ID to match completion. On success task.result() contains an immutable shared PackReport. The report distinguishes offered and installed revisions, expiration and coverage. The general packs(request) call also supports regions, overlapping boxes, geodesic radii, collections and matching terrain, shapes or station data.

```cpp
chart_api::chart::PackRequest request;
request.action = chart_api::chart::PackAction::install;
request.radii.push_back({{40.6892, -74.0445}, 20});
request.matchingTerrain = true;
request.preview = true;
auto submitted = engine->storage().packs(request);
```

Review downloadBytes, temporaryBytes, installationBytes and availableBytes. Present noaaAgreement() when required and record explicit consent via acceptNoaaAgreement. Retain the available report’s `catalogue` in the preview and installation requests to pin the reviewed revisions. Submit the confirmed selection with `preview` cleared. For USB media choose installMedia and supply manifest or directory paths in media. The native installer validates volumes and activates revisions using the same recovery process as the CLI. Provide any required catalogue alongside the media. Verify with verifyPack(id), update with updatePack(id) and remove with removePack(id). PackAction::update with allInstalled updates everything that the publisher still offers and leaves the rest. Set `pruneReplaced` to delete each replaced revision after activation. A revision with a reader stays until PackAction::prune. Offline policy prohibits network acquisition. See the [pack guide](../packs.md) for selection and provider limitations.

## Updates

For each `PackInfo` from `availablePacks()`, use `packCurrent` to check the installed revision, `packAvailable` to exclude withdrawn or expired offers, and `packUpdate` to decide whether to offer an update. `transferBytes` estimates the remaining transfer, accounting for partial downloads. Use the preview report for storage checks.

`updatePacks()` updates all eligible installed packs using the current catalogue. `verifyPacks()` checks all installed packs locally. `prunePacks()` removes unused revisions. These shortcuts use the normal task, event and consent rules. For a preview, explicit consent, detailed progress or pruning on replacement, submit a `PackRequest` instead. `PackUpdateAvailable` excludes expired offers even when the check report includes an expired installation.

## Maintenance and progress

cacheStatus reports disposable bytes and available space. run with Maintenance::trimCache enforces the configured budget. pruneCache removes obsolete entries. prepareCatalogue, prepareCachedCharts and prepareCachedRelief return CacheTask handles. Use StorageRequest for targeted preparation or provider and radius downloads. Use submit(BatchOptions) for basemaps, local imports, global or regional relief, station preparation and the other [mapped jobs](cli-api-mapping.md). This path retains terminal diagnostics. Display-only requests need the SDL runner. processPacks is synchronous for applications supplying their own worker and log sink.

Transfer and preparation callbacks report fractions when available. Inspect capabilities before pause or resume. Supported transfers use cooperative interruption and restart using eligible staged data. Some files can be transferred again. A paused job occupies a scheduler slot. Resume or cancel it before waiting for later jobs. Cancellation is cooperative and a native step already committing can complete successfully. Verification, cache scans, PDF export and imports can take time to reach a cancellation point. Retain the operation until completion and inspect its result even after requesting cancellation.
