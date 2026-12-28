/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/processing/commands.hpp"
#include "hydro/hydro.hpp"
#include "facade/runtime/background_loader.hpp"
#include "facade/runtime/viewer.hpp"
#include "charts/basemap_mesh.hpp"
#include "charts/basemap_sources.hpp"
#include "charts/cache.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/cached_preparation.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/charts.hpp"
#ifdef CHART_API_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif
#include "core/navigation.hpp"
#include "enc/catalogue.hpp"
#include "downloader/osea_catalog.hpp"
#include "noaa/noaa_raster.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "relief/world_relief.hpp"
#include "render/renderer.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/terrain_store.hpp"
#include "platform/files.hpp"
#ifdef _WIN32
#include <SDL.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <ctime>
#include <mutex>
#include <thread>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <syncstream>
#include <utility>
#include <vector>

namespace chart::app::cli {

int runReliefCommand(const Options& options, std::stop_token stop, const std::function<void(double)>& notify) {
    constexpr std::size_t mebibyte = 1024 * 1024;
    const auto& cache = options.sources.cacheDirectory;
    const auto resolution = options.worldResolution.value_or(chart::WorldReliefResolution::coarse);
    const auto progress = [&](std::size_t complete, std::size_t total, std::string_view message) {
        if (notify && total) notify(double(complete)/total);
        std::osyncstream out(std::clog);
        out << '[' << complete << '/' << total << "] " << message << '\n';
    };
    switch (*options.reliefCommand) {
        case ReliefCommand::providers:
        case ReliefCommand::providerInfo:
            for (const auto& provider : chart::reliefProviders()) {
                if (options.reliefProviderInfo && *options.reliefProviderInfo != provider.id) continue;
                const auto enabled = options.reliefProviders[static_cast<std::size_t>(provider.id)];
                std::cout << provider.key << " | " << provider.name << " | " << provider.version
                          << " | " << (enabled ? "enabled" : "disabled") << '\n';
                if (options.reliefProviderInfo) {
                    std::cout << "  Coverage " << provider.coverage << "\n  Nominal spacing "
                              << provider.nativeMeters << " m\n  Vertical reference " << provider.datum
                              << "\n  Terms " << provider.license << "\n  Source " << provider.source << '\n';
                }
            }
            return 0;
        case ReliefCommand::world: {
            std::optional<chart::WorldReliefResolution> lastLevel;
            std::chrono::steady_clock::time_point lastReport;
            const auto report = [&](chart::WorldReliefResolution level, std::uint64_t bytes, std::uint64_t total) {
                const auto now = std::chrono::steady_clock::now();
                if (lastLevel == level && now - lastReport < std::chrono::seconds(2) && (!total || bytes < total)) {
                    return;
                }
                if (notify && total) notify(double(bytes)/total);
                lastLevel = level;
                lastReport = now;
                std::ostringstream line;
                line << "World relief " << chart::worldReliefResolutionName(level) << " | " << std::fixed
                     << std::setprecision(1) << static_cast<double>(bytes) / mebibyte;
                if (total) line << '/' << static_cast<double>(total) / mebibyte;
                std::clog << line.str() << " MiB" << std::endl;
            };
            chart::installWorldRelief(cache, resolution, options.sources.offline, options.sources.refresh, report, stop);
            std::cout << "World relief available through " << chart::worldReliefResolutionName(resolution)
                      << " resolution\n";
            return 0;
        }
        case ReliefCommand::importWorld:
            chart::importWorldRelief(cache, resolution, options.worldReliefImport);
            std::cout << "Imported " << chart::worldReliefResolutionName(resolution) << " world relief\n";
            return 0;
        case ReliefCommand::radius:
            chart::downloadReliefRasters(options.reliefDownloadRadius->center, options.reliefDownloadRadius->nauticalMiles,
                                       cache, options.sources.offline, options.sources.resources.get(),
                                       progress, stop, {}, {}, options.reliefProviders);
            return 0;
        case ReliefCommand::bbox:
            chart::downloadReliefRasters(*options.reliefDownloadBbox, cache, options.sources.offline,
                                       options.sources.resources.get(), progress, stop, {}, {}, options.reliefProviders);
            return 0;
        case ReliefCommand::status:
        case ReliefCommand::verify: {
            const bool verify = options.reliefCommand == ReliefCommand::verify;
            const auto world = chart::worldReliefStatus(cache, verify);
            const auto bundled = chart::packagedWorldReliefStatus(verify);
            const auto normalized = chart::normalizedTerrainStatus(cache, verify);
            const auto local = chart::reliefCacheStatus(cache, verify);
            auto errors = local.invalid + normalized.invalid;
            if (bundled) {
                std::cout << "World relief | packaged coarse | " << bundled->bytes << " B | ";
                if (bundled->valid) {
                    std::cout << bundled->columns << 'x' << bundled->rows << " | offline worldwide\n";
                } else {
                    std::cout << "invalid\n";
                    ++errors;
                }
            } else if (world.empty()) {
                std::cout << "World relief | no installed grid\n";
            }
            for (const auto& level : world) {
                std::cout << "World relief | " << chart::worldReliefResolutionName(level.resolution) << " | "
                          << level.bytes << " B | ";
                if (level.partial) {
                    std::cout << "partial download\n";
                } else if (level.staged) {
                    if (level.valid) {
                        std::cout << "complete download awaiting installation\n";
                    } else {
                        std::cout << "invalid staged download | rerun --download-relief-world --relief-resolution full"
                                     " to retry verification, or add --refresh to replace it\n";
                        ++errors;
                    }
                } else if (level.valid) {
                    std::cout << level.columns << 'x' << level.rows << " | " << level.arcSeconds
                              << " arc-seconds | worldwide\n";
                } else {
                    std::cout << "invalid\n";
                    ++errors;
                }
            }
            for (const auto& provider : chart::reliefProviders()) {
                std::cout << provider.key << " | " << local.sourceTiles[static_cast<std::size_t>(provider.id)]
                          << " cached raster tiles | " << provider.coverage << '\n';
            }
            std::cout << local.sourceBytes << " B source cache\n"
                      << "Normalized terrain | " << normalized.rows << " tiles | " << normalized.bytes << " B\n";
            if (verify) std::cout << errors << " invalid relief entries\n";
            return errors == 0 ? 0 : 1;
        }
        case ReliefCommand::prune: {
            const auto result = chart::pruneNormalizedTerrain(cache, options.diskCacheMiB * mebibyte);
            std::cout << "Pruned " << result.rows << " normalized terrain tiles (" << result.bytes << " B reclaimed)\n";
            return 0;
        }
    }
    return 1;
}


void prepareCachedRelief(const Options& options, chart::WorkerPool& preparation, std::stop_token stop, const std::function<void(double)>& reportProgress) {
    const auto started = std::chrono::steady_clock::now();
    std::clog << "Scanning cached elevation rasters" << std::endl;
    const auto& sources = options.sources;
    const bool worldwide = std::ranges::any_of(options.reliefProviders, [](bool enabled) { return enabled; });
    const auto outcome = chart::prepareCachedRelief(preparation, sources.cacheDirectory, sources.resources,
        [&](std::size_t completed, std::size_t count, std::string_view label) {
            if (reportProgress && count) reportProgress(double(completed)/count);
            std::osyncstream line(std::clog);
            line << '[' << completed << '/' << count << "] relief " << label << std::endl;
        }, stop, options.reliefProviders);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
    std::cout << "Cached regional terrain ready: " << outcome.ready << '/'
              << outcome.total << " (" << elapsed.count() << " s)\n";
    std::cout << "Regional terrain preparation | built " << outcome.built << " | reused " << outcome.reused
              << " | skipped " << outcome.skipped << " | failed " << outcome.failed << '\n';
    if (outcome.skipped != 0) {
        std::cout << "Regional tiles left on worldwide terrain: " << outcome.skipped << '\n';
    }
    if (worldwide && !stop.stop_requested()) {
        const chart::View world{.center = {}, .metersPerPixel = chart::worldWidth / 640.0};
        const auto tiles = chart::prepareWorldTerrain(preparation, sources.cacheDirectory,
                                                     sources.resources, world, {640, 400});
        if (tiles) {
            std::cout << "World relief grids are installed and ready for on-demand rendering | "
                      << tiles << " normalized terrain tiles ready\n";
        }
    }
    if (outcome.ready + outcome.skipped != outcome.total) {
        throw std::runtime_error("Some cached relief tiles could not be prepared");
    }
}

} // namespace chart::app::cli
