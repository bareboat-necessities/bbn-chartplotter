/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/long_path.hpp"
#include "charts/loading/detail.hpp"
#include "charts/pack_clip.hpp"

namespace chart {

namespace chart_loading {

// A pack has its own inventory, record order and generation tree. Reuse its
// exact page directory without touching timestamps or creating per-cell locks.
std::optional<Chart> loadPacked(const ChartCompiler& compiler, const PackedChart& packed,
                               std::stop_token stop, ChartMeshRequest request, bool warmOnly, bool restrictToPack) {
    const auto& [root, revision] = packed;
    const auto& cell = revision.cell;
    if (isRasterProvider(cell.provider)) {
        auto page = loadPublishedRaster(revision, root, request, warmOnly, compiler.portrayalRevision(),
                                        compiler.resources(), stop, &compiler.rasterCache());
        if (page) compiler.retain(*page, request);
        return page;
    }
    const bool community = cell.provider == ChartProvider::openseamap;
    if ((community && !currentOseaGeneration(revision)) ||
        (!community && cell.provider != ChartProvider::noaa)) {
        throw std::runtime_error("Incompatible prepared pack generation: " + revision.identity);
    }
    if (community && !compiler.vectorPortrayal()->catalogue)
        throw std::runtime_error("OpenSeaMap packs need IHO symbols. Run chartplotter --prepare-catalogue" +
                                 cacheDirectoryOption(compiler.cacheDirectory()) + " while online and restart.");
    auto generation = std::make_shared<DatasetGeneration>(root,
        DatasetVersionRef{portablePathText(cell.source), cell.member, cell.fingerprint},
        root / "features.sqlite", stop, true);
    const auto manifest = readGenerationManifest(root, revision);
    const auto base = manifest.member.empty() ? manifest.source.filename() : fs::path(manifest.member).filename();
    const auto config = compiler.configurationFor(base, false, stop);
    const auto selector = fingerprintSources({}, stop, community ? oseaNormalization : std::string_view(manifest.member));
    const auto digest = fingerprintSources({}, stop, config + ":" + selector);
    const auto family = manifest.mesh.parent_path();
    const auto order = family.parent_path();
    if (order.parent_path() != generation->bundle() / preparedMeshDirectory ||
        !supportedPackMeshOrder(order.filename().string()) ||
        family.filename() != (community ? oseaMeshFamily : std::string_view("m"))) {
        throw std::runtime_error("Incompatible pack mesh order: " + revision.identity);
    }
    if (warmOnly) {
        request.viewport.reset();
        request.metadataOnly = true;
    }
    std::optional<Chart> page;
    bool usePrepared = manifest.mesh.filename() == digest + ".mesh";
    if (!usePrepared && config == compiler.defaultConfiguration(stop)) {
        // The harbor label changes invalidated writable caches, but did not
        // change the mesh format. Keep the labels in older immutable packs
        // only when the catalogue, default safety settings and selector match.
        const auto& catalogue = compiler.vectorPortrayal()->catalogue;
        if (catalogue) {
            const auto previous = portrayalKey({}, catalogue->layoutDigest(), stop, LabelLayout::original);
            usePrepared = manifest.mesh.filename() == fingerprintSources({}, stop, previous + ":" + selector) + ".mesh";
        }
    }
    if (usePrepared) {
        page = cachedChart(platform::extendedPath(manifest.mesh), compiler.resources(), stop, request, nullptr, false);
        if (!page) throw std::runtime_error("Unreadable prepared pack mesh: " + revision.identity);
    } else {
        // Even at default settings, local font metrics can change the atlas.
        // Never draw that mesh with different texture coordinates. As with
        // alternate safety settings, replay the pack records once per layout.
        // The inventory must identify the same mesh as the manifest.
        if (manifest.mesh != (root / revision.generationManifest).replace_extension(".mesh") ||
            !isCacheDigest(manifest.mesh.stem().string()))
            throw std::runtime_error("Incompatible prepared portrayal: " + revision.identity);
#ifdef CHART_API_HAS_FEATURE_DATABASE
        // Name the directory after this reader's mesh version, because the pack may use an older one.
        const auto packOrder = order.filename().string();
        const auto variant = compiler.cacheDirectory() / "pack-portrayal" / cell.fingerprint /
            (preparedOrderPrefix(CHART_CACHE_VERSION) + packOrder.substr(packOrder.find('-') + 1));
        const auto mesh = variant / (digest + ".mesh");
        const CacheLock lock(variant / (digest + ".lock"), stop);
        page = compiler.read(mesh, stop, request);
        if (!page) {
            if (request.preparedOnly) return {};
            auto memory = compiler.reservePreparation(base, preparationWorkspaceBytes, stop);
            FeatureStore store(generation->featureDatabase(), FeatureStore::Mode::readOnly, {.pageCacheKiB = 256});
            const auto records = store.records(generation->version(), stop, 256);
            if (!records) throw std::runtime_error("Missing prepared pack features: " + revision.identity);
            const TemporaryDirectory workspace(variant);
            compiler.compileToCache(base, *records, workspace.path(), mesh, variant / "areas.sqlite", true, stop);
            memory.reset();
            page = compiler.read(mesh, stop, request);
            if (!page) throw std::runtime_error("Cannot reopen alternate pack portrayal");
        }
#else
        throw std::runtime_error("Alternate chart pack portrayal requires feature index support");
#endif
    }
    if (warmOnly) return {};
    page->encSource = {manifest.source, cell.archiveIndex, cell.fingerprint, updateNumber(cell.update)};
    page->issueDate = cell.issueDate;
    page->generation = std::move(generation);
    page->portrayalRevision = compiler.portrayalRevision();
    if (community) {
        if (restrictToPack && !page->tiles.empty()) {
            // Union only regions with this prepared frame. A shared B1/B2
            // must not be limited to whichever directory was opened first.
            std::vector<std::shared_ptr<const std::string>> masks;
            for (const auto& other : vectorPackRoots("osea-")) {
                auto mask = packRegionMask(other);
                if (!mask) continue;
                if (other != root) {
                    const auto& b = page->bounds;
                    if (b.valid() && !packIntersects(other, b.west / metersPerDegree,
                            toGeographic({0, b.south}).latitude, b.east / metersPerDegree,
                            toGeographic({0, b.north}).latitude)) continue;
                    auto peer = packInventory(other)->active("installed", revision.identity, false);
                    if (!peer || peer->generationManifest.empty() || peer->status != InventoryStatus::prepared) continue;
                }
                masks.push_back(std::move(mask));
            }
            clipPackPage(*page, masks, stop);
        }
        page->inventoryId = revision.identity;
        page->sourcePackageVersion = revision.providerFingerprint;
        page->usageBand = chartBandForScale(page->compilationScale);
    }
    compiler.display(*page);
    compiler.retain(*page, request);
    return page;
}

std::optional<Chart> loadPublished(const ChartCompiler& compiler, const InventoryRevision& revision,
                                   std::stop_token stop, const ChartMeshRequest& request, bool warmOnly) {
    if (isRasterProvider(revision.cell.provider)) {
        auto result = loadPublishedRaster(revision, compiler.cacheDirectory(), request, warmOnly,
                                          compiler.portrayalRevision(), compiler.resources(), stop,
                                          &compiler.rasterCache());
        if (result) compiler.retain(*result, request);
        return result;
    }
    // The active/rollback reference protects the manifest. Take a lease
    // before reading it so a concurrent refresh may retire this generation.
    if (revision.cell.provider == ChartProvider::openseamap && !currentOseaGeneration(revision)) {
        throw std::runtime_error("OpenSeaMap cache format mismatch for " + revision.cell.cell +
                                 ". Download and prepare the current tile pack.");
    }
    const DatasetGeneration pin(compiler.cacheDirectory(),
        {portablePathText(revision.cell.source), revision.cell.member, revision.cell.fingerprint},
        compiler.featureDatabase(), stop);
    const auto manifest = readGenerationManifest(compiler.cacheDirectory(), revision);
    return prepareGeneration(compiler, revision.cell.provider, revision.identity, revision.cell.source,
                             manifest.source, manifest.member, revision.cell.archiveIndex, revision.cell.fingerprint,
                             revision, stop, request, warmOnly, true);
}

std::optional<Chart> loadNoaa(const ChartSources& sources, const ChartCompiler& compiler, const std::string& cell,
                              std::stop_token stop, std::string& refreshFailure,
                              const StagedNoaaCell* staged , bool warmOnly ,
                              bool downloadedAlias, InitialCell* initial) {
    const auto saved = compiler.cacheDirectory() / "noaa" / (cell + ".zip");
    std::optional<CacheLock> lock;
    const auto trace = [&](std::string_view stage) {
        if (sources.profilePreparation)
            std::osyncstream(std::cerr) << "NOAA preparation " << cell << " | " << stage << std::endl;
    };
    trace("waiting for source lock");
    if (initial) initial->lock.emplace(saved.string() + ".lock", stop, LOCK_EX | LOCK_NB);
    else if (!staged) lock.emplace(saved.string() + ".lock", stop);
    trace("source lock acquired");
    const auto installed = compiler.inventory().active("installed", cell, /*includeCoverage=*/false);
    if (initial && installed) throw std::runtime_error("NOAA cell already installed");
    const bool refresh = staged && fs::weakly_canonical(fs::absolute(staged->archive)) != saved;
    std::string key;
    if (!refresh && !downloadedAlias && installed && !installed->generationManifest.empty()) {
        // A download-only refresh can advance the raw archive independently
        // of the installed mesh. Check it during an explicit cache sweep.
        if (warmOnly && sources.meshRequest.verifyFrames && fs::is_regular_file(saved)) {
            key = fingerprintSources({saved}, stop, {}, compiler.cacheDirectory());
        }
        if (key.empty() || key == installed->cell.fingerprint) {
            return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
        }
    }
    const auto input = refresh ? staged->archive : saved;
    if (!fs::is_regular_file(input)) {
        observeLifecycle(compiler.inventory(), {"installed", cell, {}}, {SourceAvailability::missing});
        throw std::runtime_error("No cached NOAA cell to prepare for " + cell);
    }
    if (key.empty()) key = fingerprintSources({input}, stop, {}, compiler.cacheDirectory());
    std::vector<fs::path> paths;
    try {
        paths = listEncArchiveCells(input, stop);
        if (std::ranges::none_of(paths, [&](const fs::path& path) { return path.stem() == cell; })) {
            throw std::runtime_error("NOAA archive did not contain " + cell + ".000");
        }
    } catch (const std::exception& error) {
        if (!stop.stop_requested()) observeLifecycle(compiler.inventory(), {"installed", cell, key},
                                                     {SourceAvailability::corrupt, {}, error.what()});
        throw;
    }
    const auto base = std::ranges::find_if(paths, [&](const fs::path& path) { return path.stem() == cell; });
    const auto archive = fs::path("/vsizip/{" + fs::absolute(input).lexically_normal().string() + '}');
    const auto member = base->lexically_relative(archive).generic_string();
    trace("archive and fingerprint verified");
    auto result = prepareGeneration(compiler, ChartProvider::noaa, cell, saved, input, member, {}, key,
                                    installed, stop, sources.meshRequest, warmOnly, false, nullptr, {}, initial);
    trace("generation ready");
    if (refresh) {
        // The reusable download and its HTTP validators are a convenience
        // after commit. Offline reopening uses the durable manifest even if
        // the process stops during this housekeeping step.
        try {
            commitChartDownload(staged->archive, saved);
            rememberRenamedSource(staged->archive, saved, key, sources.cacheDirectory);
            observeLifecycle(compiler.inventory(), {"installed", cell, {}}, {SourceFreshness::current});
            observeLifecycle(compiler.inventory(), {"installed", cell, key}, {SourceFreshness::current});
        } catch (const std::exception& error) {
            refreshFailure = "Chart activated, but the NOAA download alias could not be updated: " +
                std::string(error.what());
            std::osyncstream(std::cerr) << refreshFailure << '\n';
        }
    }
    return result;
}

std::optional<Chart> previewOseaPage(const ChartSources& sources, const ChartCompiler& compiler,
                                    const ProviderCell& cell, const fs::path& tile, std::stop_token stop) {
    const auto& request = sources.meshRequest;
    if (!request.viewport || !cell.osea || cell.usage < 4 || cell.coverage.empty() ||
        (cell.osea->featureCount < 10'000 && cell.osea->length < 4 * 1024 * 1024)) return {};
    const auto& region = request.viewport->preferred;
    const auto sw = toGeographic({region.west, region.south});
    const auto ne = toGeographic({region.east, region.north});
    if (sw.longitude >= ne.longitude || sw.latitude >= ne.latitude) return {};
    const auto& box = cell.coverage.front();
    const auto width = std::max(0.0, std::min(ne.longitude, box.east) - std::max(sw.longitude, box.west));
    const auto height = std::max(0.0, std::min(ne.latitude, box.north) - std::max(sw.latitude, box.south));
    // Avoid paying for two nearly identical compilations on a wide view.
    if (width * height * 2 >= (box.east - box.west) * (box.north - box.south)) return {};

    // Keep a little detail in hand for zooming. The complete generation
    // always retains all SCAMIN ranges, including those beyond this page.
    const auto denominator = displayedScale({region.center(), request.viewport->metresPerPixel});
    const auto scale = static_cast<unsigned>(std::clamp(denominator * 0.85, 1.0, 200'000.0));
    const auto queryScale = cell.usage == osea::bandForScale(scale) ? scale : 0u;

    // Pick ordinals belong to the exact input stream used to build a mesh.
    // Keep the private index alive for outstanding picks, including after
    // the full mesh replaces this page. The spool and mesh can go immediately.
    struct Page {
        TemporaryDirectory directory;
        DatasetGeneration generation;
        Page(const fs::path& root, DatasetVersionRef version, std::stop_token stop)
            : directory(root), generation(directory.path(), std::move(version),
                  directory.path() / "features.sqlite", stop) {}
    };
    const auto key = fingerprintSources({}, stop, tile.string());
    const auto pack = providerPackagePath(compiler.cacheDirectory(), cell);
    auto page = std::make_shared<Page>(pack.parent_path(), DatasetVersionRef{pack.generic_string(), tile.filename().string(), key}, stop);
    const auto workspace = tile.parent_path();
    const auto mesh = workspace / "page.mesh";
    const auto decoderBytes = oseaPreparationReservation(tile, driverPreparationBytes(tile, {}, stop), stop);
    auto work = compiler.reservePreparation(tile, decoderBytes, stop);
    std::optional<Chart> chart;
    try {
        std::size_t largestGeometry{};
        auto records = spoolOseaDataset(tile, workspace, stop,
            OseaWindow{{sw.longitude, sw.latitude, ne.longitude, ne.latitude}, queryScale}, &largestGeometry, 0, cell.osea->depthTile);
        const auto compile = [&] {
            compiler.compileToCache(tile, records, workspace, mesh, workspace / "areas.sqlite", false, stop, true);
        };
#ifdef CHART_API_HAS_FEATURE_DATABASE
        const auto writerBytes = oseaWriterBytes(compiler, decoderBytes, largestGeometry);
        work.shrink(preparationWorkspaceBytes + writerBytes);
        const auto write = [&] {
            FeatureStore index(page->generation.featureDatabase(), FeatureStore::Mode::readWrite,
                               {.pageCacheKiB = 256, .resources = sources.resources,
                                .inventory = compiler.cacheDirectory() / "chart-inventory.sqlite"});
            return index.stage(page->generation.version(), records, stop);
        };
        if (writerBytes) {
            const auto [status, failure] = compileWhileIndexing(compiler.workers(), write, compile);
            if (failure) std::rethrow_exception(failure);
        } else {
            write();
            compile();
        }
#else
        work.shrink(preparationWorkspaceBytes);
        compile();
#endif
    } catch (const NoDrawableGeometry&) {
        // A neighbour may contribute only the nominal range of a light.
        // An empty offscreen page is valid. Defer its full import so that
        // it cannot stall the first visible tile for tens of seconds.
        if (width > 0 && height > 0) throw;
        const auto lower = toProjected({box.west, box.south});
        const auto upper = toProjected({box.east, box.north});
        chart.emplace();
        chart->name = cell.cell;
        chart->bounds = {lower.x, lower.y, upper.x, upper.y};
        chart->compilationScale = cell.compilationScale;
        chart->meshPage = ChartMeshPage{region};
    }
    work.reset();
    if (!chart) {
        // The temporary spatial query contains exactly the preview area.
        auto preview = request;
        preview.vectorReadAhead = false;
        chart = compiler.read(mesh, stop, preview);
    }
    if (!chart) return {};
    if (!chart->meshPage) chart->meshPage = ChartMeshPage{region, true};
    chart->meshPage->previewScale = std::max(1u, queryScale);
    chart->inventoryId = cell.id();
    chart->sourcePackageVersion = cell.version();
    chart->portrayalRevision = compiler.portrayalRevision();
    chart->usageBand = cell.usage;
    chart->generation = std::shared_ptr<const DatasetGeneration>(page, &page->generation);
    compiler.retain(*chart, request);
    return chart;
}

std::optional<Chart> loadProviderCell(const ChartSources& sources, const ChartCompiler& compiler,
                                      const ProviderCell& cell, std::stop_token stop, bool warmOnly,
                                      std::string& refreshFailure, bool useCachedArchive ,
                                      const std::function<void(std::size_t)>& decoderFinished ,
                                      InitialCell* initial) {
    const auto saved = providerPackagePath(compiler.cacheDirectory(), cell);
    fs::create_directories(saved.parent_path());
    if (cell.snapshotOnly() && sources.offline && !warmOnly && !fs::is_regular_file(saved)) {
        installBrazilRasterSnapshotSheet(compiler.cacheDirectory(), cell.cell, compiler.resources(), stop, true);
    }
    std::optional<CacheLock> cellLock;
    if (initial) initial->lock.emplace(providerCellLockPath(saved, cell), stop, LOCK_EX | LOCK_NB);
    else cellLock.emplace(providerCellLockPath(saved, cell), stop);
    const auto installed = compiler.inventory().active("installed", cell.id(), /*includeCoverage=*/false);
    if (initial && installed) throw std::runtime_error("OSEA cell already installed");
    if (!useCachedArchive && cell.installedOnly() && (!installed || installed->generationManifest.empty())) {
        throw std::runtime_error("No installed chart for " + cell.id());
    }
    std::error_code archiveError;
    const bool localGenerationOnly = (cell.snapshotOnly() || (!sources.refresh && !sources.refreshCachedCells)) &&
        !fs::is_regular_file(saved, archiveError) &&
        !(cell.osea && installed && installed->providerFingerprint != cell.version() &&
          cachedOseaSlice(saved, cell, stop));
    if (!useCachedArchive && installed && !installed->generationManifest.empty() &&
        (cell.installedOnly() || (sources.offline && !cell.osea && cell.provider != ChartProvider::cm93) ||
         !refreshFailure.empty() || localGenerationOnly)) {
        return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
    }
    std::optional<CacheLock> packageLock;
    try {
        packageLock.emplace(saved.string() + ".lock", stop, LOCK_SH);
        if (cell.provider == ChartProvider::openseamap) {
            const auto pass = sources.meshRequest.oseaPass;
            const bool current = installed && installed->providerFingerprint == cell.version() &&
                currentOseaGeneration(*installed);
            if (current) {
                try {
                    return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
                } catch (const ChartPageTooLarge&) {
                    // Even the required rectangle of a prepared mesh can be
                    // too large. A spatial query can skip finer SCAMIN blocks.
                    if (warmOnly || pass == OseaPass::display) throw;
                    checkStop(stop);
                } catch (const ResourcePressure&) {
                    // A preview can cover the wait for a decoder. During
                    // refinement keep it pending and let the loader evict
                    // and retry instead of declaring that preview complete.
                    if (warmOnly || pass != OseaPass::preview) throw;
                    checkStop(stop);
                }
            }
            // Only the selected tile enters a generation. Avoid hashing,
            // copying or decoding its neighbours on every warm page load.
            const TemporaryDirectory staging(saved.parent_path());
            const auto tile = staging.path() / (cell.cell + ".osea");
            ProviderCell stagedCell;
            {
                prep::Timer timer(prep::extract);
                stagedCell = extractOseaTile(saved, cell, tile, stop, sources.resources.get());
            }
            packageLock.reset();
            if (!warmOnly && (pass == OseaPass::preview || current)) {
                try {
                    if (auto page = previewOseaPage(sources, compiler, stagedCell, tile, stop)) return page;
                } catch (const ResourcePressure&) {
                    throw;
                } catch (const std::exception& failure) {
                    checkStop(stop);
                    std::osyncstream(std::clog) << cell.id() << ": preparing complete cell after page failure: "
                                                << failure.what() << '\n';
                }
            }
            const auto key = fingerprintSources(encSourceFiles({tile, {}, {}}), stop, oseaNormalization);
            if (pass == OseaPass::refine && !current) {
                // Publish the entire cell independently of whether every
                // visible mesh frame fits in the decoded chart budget.
                prepareGeneration(compiler, cell.provider, cell.id(), saved, tile, {}, {}, key,
                                  installed, stop, sources.meshRequest, true, false, &stagedCell, decoderFinished);
                const auto ready = compiler.inventory().active("installed", cell.id(), /*includeCoverage=*/false);
                if (!ready) throw std::runtime_error("Missing prepared OpenSeaMap cell " + cell.cell);
                try {
                    return loadPublished(compiler, *ready, stop, sources.meshRequest);
                } catch (const ChartPageTooLarge&) {
                    checkStop(stop);
                    if (auto page = previewOseaPage(sources, compiler, stagedCell, tile, stop)) return page;
                    throw;
                }
            }
            return prepareGeneration(compiler, cell.provider, cell.id(), saved, tile, {}, {}, key,
                                     installed, stop, sources.meshRequest, warmOnly, false, &stagedCell, decoderFinished, initial);
        }
        if (cell.provider == ChartProvider::cm93) {
            // A new import or a new version of the reader replaces the prepared chart.
            const auto key = fingerprintSources({saved}, stop, cm93ConversionVersion(), compiler.cacheDirectory());
            const bool current = installed && !installed->generationManifest.empty() && installed->cell.fingerprint == key;
            auto result = current ? loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly)
                                  : prepareGeneration(compiler, cell.provider, cell.id(), saved, saved, {}, {}, key, installed,
                                                      stop, sources.meshRequest, warmOnly, false, &cell, decoderFinished, initial);
            if (result) result->sourcePackageVersion = cell.version();
            return result;
        }
        const auto key = fingerprintSources({saved}, stop, {}, compiler.cacheDirectory());
        auto available = cell;
        available.packageVersion = cachedPackageVersion(saved);
        const bool currentPackage = !available.packageVersion.empty() && available.packageVersion == cell.packageVersion;
        if (isRasterProvider(cell.provider)) {
            auto result = loadRasterGeneration(available, saved, key, compiler.cacheDirectory(), compiler.inventory(),
                                               installed, sources.meshRequest, warmOnly, compiler.portrayalRevision(),
                                               compiler.resources(), stop, &compiler.rasterCache());
            if (result) {
                compiler.retain(*result, sources.meshRequest);
                const InventoryGenerationKey generation{"installed", cell.id(), result->generation->version().fingerprint};
                if (!sources.offline && refreshFailure.empty() && currentPackage &&
                    result->sourcePackageVersion == available.packageVersion) {
                    const auto fresh = cell.provider == ChartProvider::peru
                        ? InventoryObservation{SourceFreshness::publisherCurrencyUnknown, {},
                                               "The publisher catalogue does not report chart currency"}
                        : InventoryObservation{SourceFreshness::current};
                    observeLifecycle(compiler.inventory(), {"installed", cell.id(), {}}, fresh);
                    observeLifecycle(compiler.inventory(), generation, fresh);
                }
                if (result->rasterPage && result->rasterPage->hasPixels()) {
                    observeLifecycle(compiler.inventory(), generation, {PortrayalState::prepared, "bsb"});
                }
            }
            return result;
        }
        // The catalogue's edition and update describe the advertised archive.
        // A viewport may render an older cached package while refresh is deferred.
        if (!currentPackage) {
            available.edition.clear();
            available.update.clear();
        }
        const auto observeCurrent = [&] {
            if (currentPackage) observeLifecycle(compiler.inventory(), {"installed", cell.id(), key},
                                                {SourceFreshness::current});
        };
        if (installed && !installed->generationManifest.empty() && installed->cell.fingerprint == key &&
            (available.edition.empty() || updateNumber(installed->cell.edition) == updateNumber(available.edition)) &&
            (available.update.empty() || updateNumber(installed->cell.update) == updateNumber(available.update))) {
            auto result = loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
            if (result) result->sourcePackageVersion = available.packageVersion;
            observeCurrent();
            return result;
        }
        const auto bases = listEncArchiveCells(saved, stop, maxChartArchiveExpandedBytes, sources.resources.get());
        const auto base = std::ranges::find_if(bases, [&](const auto& path) { return path.stem() == cell.cell; });
        if (base == bases.end()) throw std::runtime_error("Package does not contain cell " + cell.id());
        if (std::ranges::count_if(bases, [&](const auto& path) { return path.stem() == cell.cell; }) != 1) {
            throw std::runtime_error("Ambiguous cell in package: " + cell.id());
        }
        const auto archive = fs::path("/vsizip/{" + saved.generic_string() + '}');
        const auto member = base->lexically_relative(archive).generic_string();
        const auto index = static_cast<std::size_t>(base - bases.begin());
        auto result = prepareGeneration(compiler, cell.provider, cell.id(), saved, saved, member, index, key,
                                        installed, stop, sources.meshRequest, warmOnly, false, &available);
        observeCurrent();
        if (!warmOnly) std::osyncstream(std::clog) << cell.id() << " | " << cell.producer.text()
            << " | edition " << (available.edition.empty() ? "see chart record" : available.edition)
            << " update " << (available.update.empty() ? "see chart record" : available.update) << '\n';
        return result;
    } catch (const ResourcePressure&) {
        throw;
    } catch (const std::exception& failure) {
        if (stop.stop_requested()) throw;
        refreshFailure = failure.what();
        if (packageLock && !sources.offline) noteRefresh(saved, refreshFailure);
        packageLock.reset();
        observeLifecycle(compiler.inventory(), {"installed", cell.id(), {}},
                         {SourceFreshness::failed, {}, refreshFailure});
        if (!installed || installed->generationManifest.empty()) throw;
        return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
    }
}

} // namespace chart_loading

} // namespace chart
