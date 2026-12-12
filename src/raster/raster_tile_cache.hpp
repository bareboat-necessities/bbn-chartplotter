/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/cache_pruning.hpp"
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
};

inline constexpr std::string_view rasterTileCacheDirectory = "raster-tiles";

// Scan only the disposable tile store. The limit applies to all its shards.
CachePruneResult pruneRasterTileCache(const std::filesystem::path& cacheDirectory,
    std::uintmax_t limit, std::optional<std::chrono::system_clock::time_point> unusedBefore = {},
    std::stop_token stop = {});

class RasterTileCache {
public:
    explicit RasterTileCache(const std::filesystem::path& cacheDirectory,
                             const ResourceManager* resources = nullptr);
    ~RasterTileCache();
    RasterTileCache(const RasterTileCache&) = delete;
    RasterTileCache& operator=(const RasterTileCache&) = delete;

    [[nodiscard]] std::shared_ptr<const ChartRasterTile> lookup(const RasterTileKey& key,
        Bounds interior, Bounds padded, unsigned width, unsigned height, std::stop_token stop = {});
    // Return the shared tile if another worker already published the same key.
    std::shared_ptr<const ChartRasterTile> remember(const RasterTileKey& key,
                                                   std::shared_ptr<const ChartRasterTile> tile);
    [[nodiscard]] std::optional<BsbWindow> readWindow(const std::filesystem::path& panel, Bounds bounds,
        unsigned width, unsigned height, std::stop_token stop = {});
    [[nodiscard]] double minimumProjectedMetresPerPixel(const std::filesystem::path& panel, std::stop_token stop = {});

    // Release idle tiles and readers. Tiles already held by the renderer or
    // currently being persisted keep their reservations.
    void clear();
    // Wait for queued publications and their quota pass. Closing cancels pending writes.
    void flushWrites();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
