/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/cli/commands.hpp"
#include "hydro/hydro.hpp"
#include "ui/language.hpp"
#include "app/background_loader.hpp"
#include "app/viewer.hpp"
#include "charts/basemap_mesh.hpp"
#include "charts/basemap_sources.hpp"
#include "charts/cache.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/cached_preparation.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/charts.hpp"
#ifdef BBN_HAS_FEATURE_DATABASE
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
#include "ui/viewer_layers.hpp"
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
namespace {
constexpr std::array basemapResolutions{chart::BasemapResolution::crude, chart::BasemapResolution::low,
    chart::BasemapResolution::medium, chart::BasemapResolution::high, chart::BasemapResolution::full};
} // namespace


void printBasemapStatus(const std::filesystem::path& cache) {
    const auto sources = chart::installedBasemapSources(cache);
    const chart::BasemapMeshStore meshes(cache);
    std::uintmax_t preparedBytes{};
    for (const auto level : basemapResolutions) {
        const auto source = std::ranges::find(sources, level, &chart::BasemapSource::resolution);
        std::cout << chart::basemapResolutionName(level) << " | source ";
        if (source == sources.end()) std::cout << "missing";
        else {
            std::cout << source->version << " (" << source->sourceBytes << " B";
            if (source->archiveBytes) std::cout << ", archive " << source->archiveBytes << " B";
            std::cout << ')';
        }
        std::cout << " | prepared ";
        if (meshes.available(level)) {
            const auto stats = meshes.statistics(level);
            preparedBytes += stats.preparedBytes;
            std::cout << meshes.version(level) << " (" << stats.preparedBytes << " B, " << stats.pages
                      << " land pages, " << stats.frames << " frames)";
            if (source != sources.end() && source->fingerprint != meshes.sourceFingerprint(level)) {
                std::cout << " | update awaiting preparation";
            }
        } else {
            std::cout << "missing";
        }
        std::cout << '\n';
    }
    const auto storage = chart::basemapSourceStorage(cache);
    std::cout << "Basemap storage | sources " << storage.sourceBytes << " B | prepared " << preparedBytes
              << " B | temporary " << storage.temporaryBytes + chart::preparedBasemapTemporaryBytes(cache) << " B\n";
}

void reportBasemapSourceProgress(const chart::BasemapSourceProgress& progress) {
    using Phase = chart::BasemapSourcePhase;
    std::osyncstream line(std::clog);
    if (progress.phase == Phase::catalogue) {
        line << "Checking the OpenCPN basemap catalogue" << std::endl;
        return;
    }
    line << "Basemap " << chart::basemapResolutionName(progress.resolution) << " | ";
    switch (progress.phase) {
        case Phase::catalogue: break;
        case Phase::downloading: line << "downloading archive"; break;
        case Phase::extracting: line << "extracting archive"; break;
        case Phase::validating: line << "validating shapefiles"; break;
        case Phase::publishing: line << "installing validated source"; break;
        case Phase::installed: line << "source installed"; break;
    }
    if (progress.bytes || progress.totalBytes) {
        constexpr double mib = 1024.0 * 1024.0;
        line << " | " << std::fixed << std::setprecision(1) << progress.bytes / mib;
        if (progress.totalBytes) line << '/' << progress.totalBytes / mib;
        line << " MiB";
    }
    if (progress.elapsed > std::chrono::steady_clock::duration::zero()) {
        line << " | " << std::fixed << std::setprecision(1)
             << std::chrono::duration<double>(progress.elapsed).count() << " s";
    }
    line << std::endl;
    if (const auto& profile = progress.archiveProfile) {
        const auto seconds = [](std::chrono::steady_clock::duration duration) {
            return std::chrono::duration<double>(duration).count();
        };
        line << "Basemap extraction profile | " << chart::basemapResolutionName(progress.resolution)
             << std::defaultfloat << std::setprecision(6)
             << " | archive " << progress.bytes << " B | extracted " << profile->outputBytes
             << " B | read " << seconds(profile->readTime) << " s | XZ decode " << seconds(profile->decodeTime)
             << " s | SHA-256 " << seconds(profile->hashTime) << " s | write " << seconds(profile->writeTime)
             << " s | sync " << seconds(profile->syncTime) << " s | read-ahead "
             << (profile->readAhead ? "on" : "off") << " | XZ decoders " << profile->decoders << std::endl;
    }
}

void prepareBasemapSources(const Options& options, chart::WorkerPool& preparation,
                           std::span<const chart::BasemapSource> sources) {
    const auto elapsed = [](std::chrono::nanoseconds time) {
        return std::chrono::duration<double>(time).count();
    };
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& source = sources[i];
        const auto level = chart::basemapResolutionName(source.resolution);
        const auto stats = chart::prepareBasemap(options.sources.cacheDirectory, source, preparation,
            *options.sources.resources, {}, [&](const chart::BasemapPreparationProgress& progress) {
                using Stage = chart::BasemapPreparationProgress::Stage;
                std::osyncstream line(std::clog);
                line << "Basemap [" << i + 1 << '/' << sources.size() << "] " << level << " | ";
                switch (progress.stage) {
                    case Stage::reading:
                        line << "preparing meshes";
                        if (progress.featuresRead || progress.totalFeatures) {
                            line << " | " << progress.featuresRead;
                            if (progress.totalFeatures) line << '/' << progress.totalFeatures;
                            line << " source features read";
                        }
                        break;
                    case Stage::finishing: line << "finishing queued meshes"; break;
                    case Stage::publishing: line << "syncing and publishing mesh database"; break;
                }
                line << std::endl;
            });
        std::cout << "Basemap preparation | resolution " << level << " | "
                  << (stats.reused ? "reused" : "built") << " | version " << source.version
                  << " | " << stats.pages << " land pages | " << stats.frames << " frames | "
                  << stats.preparedBytes << " B prepared | " << elapsed(stats.elapsed) << " s" << std::endl;
        if (options.rendering.profile && !stats.reused) {
            std::clog << "Basemap preparation profile | " << level << " | archive " << source.archiveBytes
                      << " B | source " << source.sourceBytes << " B | " << stats.vertices << " vertices | "
                      << stats.vertices / 3 << " triangles | peak working " << stats.peakWorkingBytes
                      << " B | source read " << elapsed(stats.sourceRead) << " s | clipping "
                      << elapsed(stats.clipping) << " s | triangulation " << elapsed(stats.triangulation)
                      << " s | compression " << elapsed(stats.compression) << " s | disk write "
                      << elapsed(stats.diskWrite) << " s\n";
        }
    }
}

// Publication callbacks can arrive hundreds of cells at a time. Sample
// independently so a blocked group still reports workers and outstanding I/O.

} // namespace chart::app::cli
