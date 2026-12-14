/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/regional_terrain.hpp"
#include "terrain/terrain_store.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <exception>
#include <mutex>
#include <stop_token>

namespace chart {

class ResourceManager;
struct RegionalReliefInputs;

struct RegionalTerrainTile {
    std::shared_ptr<const HeightTile> tile;
    bool persisted{};
    bool cached{};
    std::string pendingGeneration;
    std::uint32_t reconstructionMilliseconds{};
};

// Shared by the interactive streamer and offline preparation. Opening the
// database and normalizing a source both happen on a preparation worker.
class RegionalTerrainStore {
public:
    RegionalTerrainStore(const std::filesystem::path& cacheDirectory,
                         std::shared_ptr<const ResourceManager> resources);

    [[nodiscard]] RegionalTerrainTile load(const HeightTile& base, const RegionalReliefInputs& inputs,
                                           std::stop_token stop, bool preparation = false);
    void persistPrepared(std::span<RegionalTerrainTile* const> prepared, std::stop_token stop);

private:
    std::unique_ptr<TerrainStore> takeConnection();
    void returnConnection(std::unique_ptr<TerrainStore> connection);
    void retry(const std::exception& error);
    std::filesystem::path path_;
    std::shared_ptr<const ResourceManager> resources_;
    RegionalTerrainNames vocabulary_;
    std::mutex connectionsMutex_;
    std::array<std::unique_ptr<TerrainStore>, 8> idleConnections_;
    std::atomic<std::chrono::steady_clock::time_point> retryOpenAt_{};
};

} // namespace chart
