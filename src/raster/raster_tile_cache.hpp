/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/cache_pruning.hpp"
#include "charts/charts.hpp"
#include "raster/bsb_chart.hpp"

#include <filesystem>
#include <memory>
#include <stop_token>
#include <string_view>

namespace chart {

struct RasterTileKey {
    std::filesystem::path generation;
    unsigned level{};
    std::int64_t x{}, y{};
    RasterScaling scaling{RasterScaling::original};
};

inline constexpr std::string_view rasterTileCacheDirectory = "raster-tiles";

// Scan only the disposable tile store. The limit applies to all its shards.
CachePruneResult pruneRasterTileCache(const std::filesystem::path& cacheDirectory,
    std::uintmax_t limit, std::optional<std::chrono::system_clock::time_point> unusedBefore = {},
    std::stop_token stop = {});

class RasterTileCache {
public:
    explicit RasterTileCache(const std::filesystem::path& cacheDirectory,
                             const ResourceManager* resources = nullptr, WorkerPool* workers = nullptr);
    ~RasterTileCache();
    RasterTileCache(const RasterTileCache&) = delete;
    RasterTileCache& operator=(const RasterTileCache&) = delete;

    [[nodiscard]] std::shared_ptr<const ChartRasterTile> lookup(const RasterTileKey& key,
        Bounds interior, Bounds padded, unsigned width, unsigned height, std::stop_token stop = {},
        RasterPass pass = RasterPass::display);
    // Return the shared tile if another worker already published the same key.
    // Only preparation waits for the writer. Predictions stay in RAM until requested.
    std::shared_ptr<const ChartRasterTile> remember(const RasterTileKey& key,
        std::shared_ptr<const ChartRasterTile> tile, RasterPass pass = RasterPass::display, std::stop_token stop = {});
    [[nodiscard]] std::optional<BsbWindow> readWindow(const std::filesystem::path& panel, Bounds bounds,
        unsigned width, unsigned height, std::stop_token stop = {},
        RasterScaling scaling = RasterScaling::original);
    [[nodiscard]] double minimumProjectedMetresPerPixel(const std::filesystem::path& panel, std::stop_token stop = {});

    // Drain writes and quota work. Report failed preparation requests since
    // the previous flush. Interactive writes remain best effort.
    [[nodiscard]] bool flushWrites();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
