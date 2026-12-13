/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stop_token>

namespace chart {

class ResourceManager;

// Installed data take precedence over the build-tree copy. Resolve on a worker.
[[nodiscard]] std::filesystem::path packagedTerrainGrid();

// Immutable catalog of installed worldwide elevation levels and the
// packaged offline fallback. Load and refresh perform I/O on workers.
// Concurrent tile reads use independent GDAL handles and cache connections.
class WorldTerrainSource {
public:
    explicit WorldTerrainSource(std::filesystem::path cacheDirectory,
                              std::filesystem::path packagedGrid = {},
                              std::shared_ptr<const ResourceManager> resources = {});
    ~WorldTerrainSource();

    WorldTerrainSource(const WorldTerrainSource&) = delete;
    WorldTerrainSource& operator=(const WorldTerrainSource&) = delete;

    // Safe to read on the frame thread. Zero means discovery has not run yet.
    [[nodiscard]] std::uint64_t revision() const noexcept;
    [[nodiscard]] float availableResolutionMetres() const noexcept;
    [[nodiscard]] std::uint64_t refresh(std::stop_token stop = {});

    // Read the bundled draft while optional source discovery is in flight.
    [[nodiscard]] std::shared_ptr<const HeightTile> loadPackagedRoot(std::stop_token stop = {});
    [[nodiscard]] std::shared_ptr<const HeightTile> load(TerrainTileId id, std::stop_token stop = {},
                                                         bool prepared = false);
    // Headless callers flush the last partial publication batch after tile jobs complete.
    void flushPrepared(std::stop_token stop = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
