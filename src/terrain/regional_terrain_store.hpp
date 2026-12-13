/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"
#include "terrain/terrain_store.hpp"

#include <mutex>
#include <stop_token>

namespace chart {

class ResourceManager;
struct RegionalReliefInputs;

struct RegionalTerrainTile {
    std::shared_ptr<const HeightTile> tile;
    bool persisted{};
    bool cached{};
};

// Shared by the interactive streamer and offline preparation. Opening the
// database and normalizing a source both happen on a preparation worker.
class RegionalTerrainStore {
public:
    RegionalTerrainStore(const std::filesystem::path& cacheDirectory,
                         std::shared_ptr<const ResourceManager> resources);

    [[nodiscard]] RegionalTerrainTile load(const HeightTile& base, const RegionalReliefInputs& inputs,
                                           std::stop_token stop);

private:
    std::filesystem::path path_;
    std::shared_ptr<const ResourceManager> resources_;
    std::mutex mutex_;
    std::unique_ptr<TerrainStore> store_;
    bool openAttempted_{};
};

} // namespace chart
