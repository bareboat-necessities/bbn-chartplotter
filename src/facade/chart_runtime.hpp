#pragma once
#include "facade/runtime/cached_coverage_overlay.hpp"
#include "facade/runtime/noaa_view_loader.hpp"
#include "facade/runtime/palette_loader.hpp"
#include "facade/runtime/viewer.hpp"
#include "charts/basemap_runtime.hpp"
#include "residency.hpp"
#include "scheduler/worker_pool.hpp"

namespace chart::app {
// Lifetime follows the render surface. For the CLI, preparation workers are
// shared with startup jobs. An embedded session owns the same pool itself.
struct ChartRuntime {
    Options options;
    std::shared_ptr<WorkerPool> pool;
    WorkerPool& workers;
    std::function<void()> notify;
    BasemapRuntime basemap;
    CachedCoverageOverlay cacheCoverage{options.sources.cacheDirectory, options.sources.resources, notify};
    Residents charts;
    ChartActivation activation;
    std::vector<Bounds> bounds;
    CoverageLimits limits;
    std::optional<Point> stackCenter;
    std::optional<TerrainCanvas> terrain;
    std::optional<NoaaViewLoader> raster;
    std::optional<PaletteLoader> paletteLoader;
    std::optional<BackgroundLoader> loader;

    ChartRuntime(Options value, std::function<void()> wake, std::shared_ptr<WorkerPool> existing = {}, bool batch = false,
                 bool coastline = false)
        : options(std::move(value)),
          pool(existing ? std::move(existing)
                        : std::make_shared<WorkerPool>(options.preparationJobs.value_or(defaultWorkerCount()),
                                                       options.sources.resources)),
          workers(*pool), notify(std::move(wake)),
          basemap(workers, options.sources.cacheDirectory, options.sources.resources,
                  options.basemapEnabled && !coastline, notify) {
        activation.activatePortrayal(options.sources.portrayalRevision);
        if (options.reliefEnabled)
            terrain.emplace(workers,
                            TerrainCanvasOptions{.cacheDirectory = options.sources.cacheDirectory,
                                                 .resources = options.sources.resources,
                                                 .wake = notify,
                                                 .providers = options.reliefProviders,
                                                 .prefetchNm = options.sources.prefetchNm,
                                                 .offline = options.sources.offline || !options.reliefAutoDownload,
                                                 .viewportOnly = batch});
    }
    void load(StartupPlan& plan, View view, Point logical, double metres, double margin,
              std::shared_ptr<const ChartQuilt> quilt) {
        selectStartupCharts(plan, options, view, logical, metres, margin);
        const bool interactive = !plan.batchMode && !options.basemapOnly;
        if (interactive && plan.sources.areaView)
            plan.sources.areaView->quilt = std::move(quilt);
        // Offline recovery without a catalogue cannot rediscover a cell.
        const bool pin = !options.sources.noaaCells.empty() || !options.sources.remoteCells.empty() ||
                         (interactive && !plan.followViewport);
        loader.emplace(workers, std::move(plan.sources), interactive, pin, options.chartCacheMiB, interactive, notify);
    }
    ~ChartRuntime() {
        if (loader)
            loader->cancel();
        if (terrain)
            terrain->cancel();
        if (raster)
            raster->cancel();
    }
};
} // namespace chart::app
