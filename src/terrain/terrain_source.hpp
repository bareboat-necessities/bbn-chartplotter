/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <filesystem>
#include <memory>
#include <stop_token>

namespace chart {

class ResourceManager;

// Installed data take precedence over the build-tree copy. Resolve on a worker.
[[nodiscard]] std::filesystem::path packagedTerrainGrid();

// Single canonical worldwide raster per source instance. Select and open on
// demand, then reuse the raster and normalized cache. Concurrent load calls
// are serialized because GDAL datasets and the persistent connection have
// single-thread ownership. The constructor performs no disk or network I/O.
class WorldTerrainSource {
public:
    explicit WorldTerrainSource(std::filesystem::path cacheDirectory,
                              std::filesystem::path packagedGrid = {},
                              std::shared_ptr<const ResourceManager> resources = {});
    ~WorldTerrainSource();

    WorldTerrainSource(const WorldTerrainSource&) = delete;
    WorldTerrainSource& operator=(const WorldTerrainSource&) = delete;

    [[nodiscard]] std::shared_ptr<const HeightTile> load(TerrainTileId id, std::stop_token stop = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
