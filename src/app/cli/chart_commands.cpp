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
#include "render/screen_layout.hpp"
#include "render/window_scale.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/terrain_store.hpp"
#include "ui/magnification.hpp"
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

void prepare(const Options& options, chart::WorkerPool& preparation, std::stop_token stop, const std::function<void(double)>& reportProgress) {
    ChartStats stats;
    std::vector<chart::Bounds> bounds;
    const bool steep = options.reliefEnabled && options.tilt.value_or(0) > options.reliefStyle.tiltThreshold;
    auto sources = options.sources;
    sources.meshRequest.metadataOnly = true;
    // The relief pass uses chart bounds for the initial view. Only 2D cache
    // preparation needs to confirm every prepared portrayal frame here.
    sources.meshRequest.verifyFrames = !steep;
    const auto& requestedView = options.view ? options.view : options.sources.area;
    // Same logical pixels as the viewer in a window of this size. See show().
    // The automatic scale of a phone is unknown here, and leaves the area and NOAA's density alone.
    const auto magnification = fitMagnification(
        startupMagnification(options, readMagnification(options.sources.cacheDirectory).value_or(Magnification{})),
        options.uiScale.value_or(1), {double(options.width), double(options.height)});
    const auto scale = windowScaleThousandths(magnification.window) / 1000.;
    const auto size = logicalWindowSize(options.width, options.height, scale);
    const auto fittedView = [&](chart::Bounds initial) {
        Navigation camera;
        camera.setReliefStyle(options.reliefStyle);
        camera.setReliefEnabled(options.reliefEnabled);
        camera.fit(initial, size, options.view ? 1.0 : 0.88,
                   options.rotation.value_or(0), options.tilt.value_or(0));
        if (startsOnRasterCharts(options, sources, requestedView, camera.view(), size)) {
            camera.zoom(1 / std::max(1., scale), {size.x * .5, size.y * .5});
        }
        return camera.view();
    };
    if (!options.prepareRelief && std::ranges::any_of(sources.providers, chart::isRasterProvider)) {
        sources.meshRequest.rasterPass = chart::RasterPass::prepare;
        if (requestedView) {
            // As in selectStartupCharts, fit first with the viewer's actual
            // relief style, then remove the terrain margin from the chart plane.
            auto plane = fittedView(initialBounds(requestedView));
            plane.relief.mode = chart::ReliefPresentation::standard;
            auto viewport = chart::noaaViewport(plane, size, symbolMargin(magnification.symbols));
            if (viewport.meshViewport) {
                viewport.meshViewport->metresPerPixel *= std::min(size.x / options.width, size.y / options.height);
            }
            sources.meshRequest.viewport = viewport.meshViewport;
            // Prepare the same automatic sheets as the viewer at this size.
            // Preserve a separate explicit --area as the source restriction.
            if (std::ranges::any_of(chart::chartProvidersForView(sources.providers, viewport), chart::isRasterProvider)) {
                sources.areaView = viewport;
                if (!hasSources(sources)) sources.area = viewport.area;
            }
        }
    }
    sources.optionalAreaCoverage = options.prepareRelief && sources.offline && (options.view || sources.area)
        && sources.noaaCells.empty() && sources.remoteCells.empty() && sources.localInputs.empty();
    if (!hasSources(sources)) {
        if (options.view && (sources.optionalAreaCoverage || !sources.providers.empty())) sources.area = options.view;
        else if (sources.enableNoaa) sources.noaaCells.push_back(defaultCell(sources, false));
        else throw std::invalid_argument("--prepare-only requires --area, --view or local charts");
    }
    chart::streamCharts(sources, [&](chart::Chart entry) {
        stats.add(entry);
        bounds.push_back(entry.bounds);
    }, [&](const chart::LoadProgress& progress) {
        if (options.rendering.profile) std::clog << "Chart preparation " << progress.completed << '/'
            << progress.total << " | " << progress.label << std::endl;
        if (reportProgress && progress.total) reportProgress(double(progress.completed)/progress.total);
    }, stop, &preparation);
    if (!sources.optionalAreaCoverage && stats.cells == 0 && stats.rasterCharts == 0) {
        throw std::runtime_error("No charts were loaded");
    }
    stats.print();
    if (options.portrayal == Portrayal::noaa || steep) {
        const auto view = fittedView(requestedView ? initialBounds(requestedView) : chart::combinedBounds(bounds));
        if (steep) {
            const auto started = std::chrono::steady_clock::now();
            const bool worldwide = std::ranges::any_of(options.reliefProviders, [](bool enabled) { return enabled; });
            chart::ReliefLoader relief(preparation, options.sources.cacheDirectory,
                                      options.sources.offline || !options.reliefAutoDownload, true, 0,
                                      {}, chart::ReliefRasterSource{
                                          .providers = options.reliefProviders, .prewarmHeightfields = worldwide},
                                      options.sources.resources);
            relief.requestViewport(view, size, chart::Activity::idle, true);
            relief.wait();
            const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
            if (auto update = relief.take(); update && update->normalized) {
                std::cout << "Prepared " << update->normalized << " relief tile(s) | normalized heightfields "
                          << update->normalized << '\n';
            } else {
                const auto tiles = worldwide ? chart::prepareWorldTerrain(preparation, options.sources.cacheDirectory,
                                                                          options.sources.resources, view, size) : 0;
                if (tiles != 0) {
                    std::cout << "World draft relief available for " << tiles << " tile(s) in the preparation area\n";
                } else if (options.prepareRelief) {
                    throw std::runtime_error("Relief unavailable for the preparation area");
                } else {
                    std::cerr << "Relief unavailable for the initial view\n";
                }
            }
            if (options.rendering.profile) {
                std::clog << "Relief preparation: " << elapsed.count() << " s\n";
            }
        } else {
            // Cache the padded image that a window of this size requests.
            const auto visible = rasterViewport(view, size, options.width, options.height, scale);
            const auto [extent, width, height] = chart::padNoaaRaster(visible.bounds, visible.width, visible.height);
            if (!chart::loadNoaaRaster(extent, width, height, visible.dpi, options.sources.cacheDirectory, options.sources.offline,
                                      options.sources.refresh)) {
                throw std::runtime_error("Official NOAA portrayal is unavailable for the initial view");
            }
            std::cout << "Prepared official NOAA ENC Viewer portrayal\n";
        }
    }
}

void downloadCharts(const Options& options, std::stop_token stop, const std::function<void(double)>& reportProgress) {
    const auto report = [&](std::string_view group, std::size_t completed, std::size_t total,
                           std::string_view label) {
        std::osyncstream line(std::clog);
        if (reportProgress && total) reportProgress(double(completed)/total);
        line << group;
        if (total) line << " [" << completed << '/' << total << ']';
        line << ' ' << label << std::endl;
    };
    bool failed = false;
    const auto download = [&](std::string_view group, const auto& action) {
        try {
            action();
        } catch (const std::exception& error) {
            std::cerr << group << " cache operation failed. " << error.what() << '\n';
            failed = true;
        }
    };
    for (const auto& [provider, region] : options.downloadProviders) {
        const std::string title(provider == chart::ChartProvider::noaa ? "NOAA USA" : chart::oseaProvider(region).title);
        std::clog << (options.sources.offline ? "Checking " : "Caching ") << title << std::endl;
        download(title, [&] {
            chart::downloadProviderCharts(options.sources, provider, [&](chart::LoadProgress progress) {
                report(title, progress.completed, progress.total, progress.label);
            }, stop, region);
        });
    }
    if (options.downloadRadius) {
        const auto& area = *options.downloadRadius;
        std::clog << (options.sources.offline ? "Checking cached sources within " : "Caching sources within ")
                  << area.nauticalMiles << " NM of " << area.center.x << ", " << area.center.y << std::endl;
        download("Chart", [&] {
            chart::downloadChartsForRadius(options.sources, area.center, area.bounds, area.nauticalMiles,
                [&](chart::LoadProgress progress) { report("Charts", progress.completed, progress.total, progress.label); },stop);
        });
        if (options.reliefEnabled) {
            download("Relief", [&] {
                chart::downloadReliefRasters(area.center, area.nauticalMiles, options.sources.cacheDirectory,
                    options.sources.offline, options.sources.resources.get(),
                    [&](std::size_t completed, std::size_t total, std::string_view label) {
                        report("Relief", completed, total, label);
                    }, stop, {}, {}, options.reliefProviders);
            });
        }
    }
    if (failed) throw std::runtime_error("Some sources could not be cached");
    std::cout << (options.sources.offline ? "Cached sources checked\n" : "Cache downloads complete\n");
}


} // namespace chart::app::cli
