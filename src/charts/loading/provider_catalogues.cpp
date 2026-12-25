/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

std::vector<fs::path> encSourceFiles(const EncSource& source) {
    if (source.path.empty()) return {};
    if (source.path.extension() == ".000") return localCellUpdates(source.path);
    if (source.path.extension() == ".osea") {
        auto depth = source.path;
        depth.replace_extension(".oh6");
        if (fs::is_regular_file(depth)) return {source.path, depth};
    }
    return {source.path};
}

std::string encSourcesFingerprint(const std::vector<fs::path>& paths, std::stop_token stop,
                                  std::string_view context, const fs::path& cacheDirectory) {
    return fingerprintSources(paths, stop, context, cacheDirectory);
}

std::vector<ChartProvider> requestedProviderCatalogues(const ChartSources& sources) {
    std::vector<ChartProvider> providers;
    if (sources.area) {
        auto viewport = sources.areaView.value_or(ChartViewport{*sources.area, 6});
        viewport.area = *sources.area;
        providers = chartProvidersForView(sources.providers, viewport);
    }
    for (const auto& id : sources.remoteCells) {
        const auto prefix = id.find(':');
        if (prefix == id.npos) continue;
        const auto provider = chartProviderById(id.substr(0, prefix));
        if (provider && std::ranges::find(sources.providers, *provider) != sources.providers.end() &&
            std::ranges::find(providers, *provider) == providers.end()) {
            providers.push_back(*provider);
        }
    }
    return providers;
}

bool noaaCatalogueForView(const ChartSources& sources, std::span<const ChartProvider> regional) {
    if (!sources.enableNoaa) return false;
    // Inland US and marine NOAA coverage overlap. A USACE discovery hit
    // must not suppress a cold NOAA catalogue, including on initial load.
    // Imported CM93 cells can lie anywhere and say nothing about the region.
    if (!sources.offline && (!sources.automaticRegionalProviders ||
        std::ranges::all_of(regional, [](auto provider) { return provider == ChartProvider::cm93; }) ||
        std::ranges::find(regional, ChartProvider::usace) != regional.end())) return true;
    std::error_code ignored;
    return (sources.offline && hasNoaaPacks()) || fs::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored);
}

std::shared_ptr<const ProviderCatalogue> loadProviderCatalogues(const ChartSources& sources,
    std::span<const ChartProvider> providers, std::stop_token stop) {
    std::shared_ptr<ProviderCatalogue> result;
    ChartProviderSelection refreshed{0};
    for (const auto provider : providers) {
        if (stop.stop_requested()) return sources.providerCatalogue;
        const auto& descriptor = chartProvider(provider);
        try {
            auto catalogue = provider == ChartProvider::openseamap
                ? openOseaRegions(sources.cacheDirectory, sources.catalogueRefresh, sources.offline,
                                  stop, sources.resources.get(), sources.providerCatalogue.get())
                : openProviderCatalogue(provider, sources.cacheDirectory, sources.catalogueRefresh,
                                        sources.offline, stop, sources.resources.get());
            if (stop.stop_requested()) return sources.providerCatalogue;
            if (!result) {
                result = std::move(catalogue);
            } else {
                if (refreshed.contains(provider)) {
                    std::erase_if(*result, [&](const auto& row) { return row.second.provider == provider; });
                }
                result->merge(*catalogue);
            }
            refreshed.set(provider, true);
        } catch (const std::exception& failure) {
            if (stop.stop_requested()) return sources.providerCatalogue;
            std::osyncstream(std::cerr) << descriptor.title << ": " << failure.what() << '\n';
        }
        if (sources.refreshStatus) {
            if (provider == ChartProvider::openseamap) {
                for (auto region : oseaRegions)
                    sources.refreshStatus(std::string(oseaProvider(region).title),
                                          readRefreshStatus(oseaCataloguePath(sources.cacheDirectory, region)));
            } else {
                sources.refreshStatus(std::string(descriptor.title),
                                      readRefreshStatus(providerCataloguePath(sources.cacheDirectory, provider)));
            }
            if (provider == ChartProvider::peru) {
                sources.refreshStatus("Peru SEHINAV river raster", readRefreshStatus(
                    providerCataloguePath(sources.cacheDirectory, provider).parent_path() / sehinavCatalogueFile));
            }
        }
    }
    // Retain unaffected providers and the last good rows of failed refreshes.
    // The old snapshot may still be in use by workers from the previous view.
    if (stop.stop_requested()) return sources.providerCatalogue;
    if (!result) return sources.providerCatalogue ? sources.providerCatalogue : std::make_shared<ProviderCatalogue>();
    if (sources.providerCatalogue) {
        for (const auto& [id, cell] : *sources.providerCatalogue) {
            if (stop.stop_requested()) return sources.providerCatalogue;
            if (!refreshed.contains(cell.provider)) result->emplace(id, cell);
        }
    }
    return result;
}

fs::path remoteChartArchive(const ChartSources& sources, const std::string& id) {
    if (const auto* provider = remoteProviderCell(sources, id)) return provider->sourcePath(sources.cacheDirectory);
    return remoteArchive(sources, id);
}

void prefetchChartPackages(const ChartSources& sources, const std::vector<std::string>& cells,
                           std::stop_token stop, CellCancellation* cancellation) {
    if (sources.offline || !sources.prefetchNm || cells.empty() || stop.stop_requested()) return;
    RemoteDownloads downloads(sources, cells, cells.size(), nullptr, Priority::nearbyChart, stop, cancellation);
    std::exception_ptr failure;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        auto result = downloads.takeNext(stop);
        if (!result) return;
        // Allow the other transfer to finish even if one package failed.
        if (!failure) failure = result->second.error;
    }
    if (failure && !stop.stop_requested()) std::rethrow_exception(failure);
}

namespace chart_loading {

std::size_t cacheChartPackages(const ChartSources& sources, const std::vector<std::string>& cells, bool verifyCached,
                               const std::function<void(LoadProgress)>& onProgress, std::stop_token stop) {
    std::size_t failures = 0;
    const auto progress = [&](std::size_t completed, std::size_t total, std::string label) {
        if (onProgress && !stop.stop_requested()) onProgress({completed, total, std::move(label)});
    };
    const auto snapshot = brazilRasterSnapshotPath(sources.cacheDirectory);
    const auto label = [&](const std::string& id) {
        if (verifyCached && isCommunityChart(id)) return remoteChartArchive(sources, id).filename().string();
        return remoteChartArchive(sources, id) == snapshot
            ? "brasil: OpenCPN RNC " + std::string(brazilRasterSnapshotDate) : id;
    };
    if (sources.offline) {
        for (std::size_t index = 0; index < cells.size() && !stop.stop_requested(); ++index) {
            const auto& cell = cells[index];
            const auto path = remoteChartArchive(sources, cell);
            const bool present = fs::is_regular_file(path);
            const auto* provider = remoteProviderCell(sources, cell);
            if (present) {
                try {
                    if (provider && provider->osea) validateOseaPack(path, *provider, stop);
                    else if (path == snapshot) verifyBrazilRasterSnapshot(path, stop);
                    else if (!provider && verifyCached) validateNoaaCellArchive(path, cell, stop);
                } catch (const std::exception& failure) {
                    if (stop.stop_requested()) return failures;
                    ++failures;
                    progress(index + 1, cells.size(), label(cell) + ": " + failure.what());
                    continue;
                }
            }
            failures += !present;
            progress(index + 1, cells.size(), label(cell) + (present ? ": cached" : ": archive not cached"));
        }
    } else if (!stop.stop_requested()) {
        RemoteDownloads downloads(sources, cells, cells.size(), nullptr, Priority::visibleChart, stop, nullptr, verifyCached);
        for (std::size_t completed = 0; completed < cells.size(); ++completed) {
            auto result = downloads.takeNext(stop);
            if (!result) return failures;
            auto& [index, download] = *result;
            const auto& cell = cells[index];
            try {
                if (download.error) std::rethrow_exception(download.error);
                if (!download.refreshFailure.empty()) throw std::runtime_error(download.refreshFailure);
                progress(completed + 1, cells.size(), label(cell) + (download.downloadedAlias ? ": downloaded" : ": cached"));
            } catch (const std::exception& failure) {
                ++failures;
                progress(completed + 1, cells.size(), label(cell) + ": " + failure.what());
            }
        }
    }
    return failures;
}

// Depth digests are independent of geographic archives. Collect references
// while all selected cells are available, before collapsing pack aliases.
using OseaSupplements = std::map<std::string_view, const ProviderCell*>;

static void selectSupplement(OseaSupplements& selected, const ProviderCell& cell) {
    if (cell.osea && !cell.osea->depthSha256.empty())
        selected.try_emplace(cell.osea->depthSha256, &cell);
}

static std::size_t cacheSupplements(const OseaSupplements& selected, bool offline, std::stop_token stop,
                                    const ResourceManager* resources) {
    std::size_t failures = 0;
    for (const auto& [digest, cell] : selected) {
        if (stop.stop_requested()) break;
        try {
            cacheOseaDepth(*cell, offline, stop, resources);
        } catch (const std::exception& error) {
            if (stop.stop_requested()) break;
            ++failures;
            std::osyncstream(std::cerr) << "OSEA supplement " << cell->id() << ": " << error.what() << '\n';
        }
    }
    return failures;
}

} // namespace chart_loading

void downloadProviderCharts(const ChartSources& input, ChartProvider provider,
                            const std::function<void(LoadProgress)>& onProgress, std::stop_token stop, OseaRegion region) {
    if (stop.stop_requested()) return;
    auto sources = input;
    const auto& cache = sources.cacheDirectory;
    sources.refreshCachedCells = sources.refresh || sources.cellRefresh.manualSince != RefreshTime{} ||
                                 sources.cellRefresh.maxAge.count() > 0;
    std::vector<std::string> cells;
    chart_loading::OseaSupplements supplements;
    fs::path catalogue;
    bool complete = true;
    if (provider == ChartProvider::noaa) {
        sources.providerCatalogue.reset();
        catalogue = cache / "noaa" / "catalog-v1.txt";
        cells = withNoaaCatalogueRefresh(cache, sources.catalogueRefresh, sources.offline, stop,
            [&](bool refresh) { return allNoaaCells(cache, refresh, sources.offline, stop); });
    } else if (provider == ChartProvider::openseamap) {
        catalogue = oseaCataloguePath(cache, region);
        sources.providerCatalogue = openOseaRegion(region, cache, sources.catalogueRefresh, sources.offline,
                                                   stop, sources.resources.get());
        // One archive may contain thousands of tiles across multiple bands.
        // Keep a single representative per digest, independent of map order.
        std::map<std::string_view, std::string_view> packs;
        for (const auto& [id, cell] : *sources.providerCatalogue) {
            if (stop.stop_requested()) return;
            chart_loading::selectSupplement(supplements, cell);
            complete &= cell.osea->pack->releaseComplete;
            const auto [it, inserted] = packs.try_emplace(cell.archiveId(), id);
            if (!inserted && id < it->second) it->second = id;
        }
        cells.reserve(packs.size());
        for (const auto& [digest, id] : packs) cells.emplace_back(id);
        std::ranges::sort(cells);
    } else {
        throw std::invalid_argument("Full downloads support NOAA ENC and regional OpenSeaMap charts");
    }
    if (stop.stop_requested()) return;
    if (cells.empty()) throw std::runtime_error("No active chart packages in " + catalogue.string());
    // A failed catalogue refresh can still supply useful cached coverage.
    // Finish all available packages but do not claim the update succeeded.
    const bool checkUpdates = !sources.offline && (sources.catalogueRefresh.manualSince != RefreshTime{} ||
                                                  sources.catalogueRefresh.maxAge.count() > 0);
    const auto failure = checkUpdates ? readRefreshStatus(catalogue).failure : std::string{};
    std::size_t failed = 0;
    if (provider == ChartProvider::noaa && !sources.offline) {
        cacheNoaaCollection(cache / "noaa", cells, sources.cellRefresh, sources.refresh,
            [&](std::size_t done, std::size_t total, std::string label) {
                if (onProgress) onProgress({done, total, std::move(label)});
            }, stop, sources.resources.get());
    } else {
        failed = cacheChartPackages(sources, cells, true, onProgress, stop);
        failed += chart_loading::cacheSupplements(supplements, sources.offline, stop, sources.resources.get());
    }
    if (stop.stop_requested()) return;
    if (failed) throw std::runtime_error(std::to_string(failed) + " of " + std::to_string(cells.size() + supplements.size()) +
                                         " chart packages missing or invalid");
    if (!failure.empty()) throw std::runtime_error("Used the cached catalogue after refresh failed: " + failure);
    if (!complete) throw std::runtime_error("OSEA release is still in progress. Retry with --refresh.");
}

void downloadChartsForRadius(const ChartSources& input, Point longitudeLatitude, ChartArea bounds, double radiusNm,
                             const std::function<void(LoadProgress)>& onProgress, std::stop_token stop) {
    Bounds area{bounds.west, bounds.south, bounds.east, bounds.north};
    if (area.east < area.west) area.east += 360;
    if (!area.valid() || !std::isfinite(radiusNm) || radiusNm <= 0) {
        throw std::invalid_argument("Chart download requires a valid geographic radius");
    }
    auto sources = input;
    sources.refreshCachedCells = sources.refresh || sources.cellRefresh.manualSince != RefreshTime{} ||
                                 sources.cellRefresh.maxAge.count() > 0;
    std::vector<ChartProvider> providers;
    for (const auto provider : sources.providers) {
        const auto& descriptor = chartProvider(provider);
        if (!descriptor.hasCatalogue()) continue;
        if (!sources.automaticRegionalProviders || !descriptor.overlapsCoverageHint ||
            descriptor.overlapsCoverageHint(area)) {
            providers.push_back(provider);
        }
    }

    std::size_t failures = 0;
    const auto progress = [&](std::size_t completed, std::size_t total, std::string label) {
        if (onProgress && !stop.stop_requested()) onProgress({completed, total, std::move(label)});
    };
    if (!sources.providerCatalogue) {
        auto catalogues = std::make_shared<ProviderCatalogue>();
        for (const auto provider : providers) {
            if (stop.stop_requested()) return;
            const auto& descriptor = chartProvider(provider);
            if (provider == ChartProvider::openseamap) {
                for (auto region : oseaRegions) {
                    const auto market = oseaProvider(region);
                    if (!market.overlapsCoverageHint(area)) continue;
                    try {
                        auto rows = openOseaRegion(region, sources.cacheDirectory, sources.catalogueRefresh,
                                                   sources.offline, stop, sources.resources.get());
                        if (rows->empty()) throw std::runtime_error("regional catalogue unavailable");
                        catalogues->merge(*rows);
                    } catch (const std::exception& failure) {
                        if (stop.stop_requested()) return;
                        ++failures;
                        progress(0, 0, std::string(market.title) + ": " + failure.what());
                    }
                }
                continue;
            }
            try {
                if (sources.offline && provider != ChartProvider::peru && descriptor.readCatalogue &&
                    !fs::is_regular_file(providerCataloguePath(sources.cacheDirectory, provider))) {
                    if (sources.automaticRegionalProviders) continue;
                    throw std::runtime_error("catalogue is not cached");
                }
                const auto catalogue = openProviderDownloadCatalogue(provider, sources.cacheDirectory,
                    sources.catalogueRefresh, sources.offline, stop, sources.resources.get());
                catalogues->merge(*catalogue);
            } catch (const std::exception& failure) {
                ++failures;
                progress(0, 0, std::string(descriptor.title) + ": " + failure.what());
            }
        }
        sources.providerCatalogue = std::move(catalogues);
    }
    std::vector<ChartInventoryCell> regional;
    for (const auto& [id, cell] : *sources.providerCatalogue) {
        if (stop.stop_requested()) return;
        if (!cell.installedOnly() && std::ranges::find(providers, cell.provider) != providers.end()) {
            regional.push_back(cell.inventoryCell(sources.cacheDirectory));
        }
    }
    // A publisher catalogue can overlap regional coverage. The viewport's
    // regional display preference is not a download selection rule.
    const bool includeNoaa = sources.enableNoaa &&
        (!sources.offline || !sources.automaticRegionalProviders ||
         fs::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt"));
    if (sources.offline && !includeNoaa && regional.empty()) {
        throw std::runtime_error("Offline chart coverage checks require a cached chart catalogue");
    }
    const auto select = [&](bool noaa, bool refresh) {
        return chartCellsWithinRadius(longitudeLatitude, radiusNm, regional, sources.cacheDirectory,
                                     noaa, refresh, sources.offline, stop);
    };
    std::vector<std::string> cells;
    try {
        cells = includeNoaa ? withNoaaCatalogueRefresh(sources.cacheDirectory, sources.catalogueRefresh, sources.offline,
            stop, [&](bool refresh) { return select(true, refresh); }, [&](std::string failure) {
                progress(0, 0, "NOAA catalogue: " + failure);
            }) : select(false, false);
    } catch (const std::exception& failure) {
        if (stop.stop_requested()) return;
        if (!includeNoaa) throw;
        ++failures;
        progress(0, 0, "NOAA catalogue: " + std::string(failure.what()));
        cells = select(false, false);
    }
    chart_loading::OseaSupplements supplements;
    for (const auto& id : cells) {
        if (stop.stop_requested()) return;
        if (const auto* cell = remoteProviderCell(sources, id))
            chart_loading::selectSupplement(supplements, *cell);
    }
    std::set<fs::path> packages;
    std::erase_if(cells, [&](const auto& id) { return !packages.insert(remoteChartArchive(sources, id)).second; });
    if (cells.empty()) progress(0, 0, "No chart packages selected within the radius");
    else failures += cacheChartPackages(sources, cells, false, onProgress, stop);
    failures += chart_loading::cacheSupplements(supplements, sources.offline, stop, sources.resources.get());
    if (failures && !stop.stop_requested()) {
        throw std::runtime_error("Some chart catalogues or packages could not be cached");
    }
}

} // namespace chart
