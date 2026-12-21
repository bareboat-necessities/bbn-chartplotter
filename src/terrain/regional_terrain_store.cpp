/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/regional_terrain_store.hpp"

#include "relief/relief_loader.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/terrain_trace.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <utility>

namespace chart {

RegionalTerrainStore::RegionalTerrainStore(const std::filesystem::path& cacheDirectory,
                                           std::shared_ptr<const ResourceManager> resources)
    : path_(cacheDirectory.empty() ? std::filesystem::path{} :
            cacheDirectory / terrainStoreCacheDirectory / normalizedTerrainDatabaseName),
      resources_(std::move(resources)) {}

void RegionalTerrainStore::retry(const std::exception& error) {
    const auto now = std::chrono::steady_clock::now();
    if (retryOpenAt_.exchange(now + std::chrono::seconds(2)) <= now) {
        std::clog << "Regional terrain cache: " << error.what() << '\n';
    }
}

std::unique_ptr<TerrainStore> RegionalTerrainStore::takeConnection() {
    if (path_.empty()) return {};
    {
        const auto waiting = terrain_trace::now();
        const std::lock_guard lock(connectionsMutex_);
        terrain_trace::duration("regional_cache_connection_pool_wait", waiting);
        for (auto& connection : idleConnections_) {
            if (connection) return std::move(connection);
        }
    }
    if (std::chrono::steady_clock::now() < retryOpenAt_.load()) return {};
    try {
        return std::make_unique<TerrainStore>(path_);
    } catch (const std::exception& error) {
        retry(error);
        return {};
    }
}

void RegionalTerrainStore::returnConnection(std::unique_ptr<TerrainStore> connection) {
    if (!connection) return;
    const std::lock_guard lock(connectionsMutex_);
    for (auto& slot : idleConnections_) {
        if (slot) continue;
        slot = std::move(connection);
        return;
    }
}

RegionalTerrainTile RegionalTerrainStore::load(const HeightTile& base, const RegionalReliefInputs& inputs,
                                                std::stop_token stop, bool preparation) {
    using Clock = std::chrono::steady_clock;
    if (stop.stop_requested()) return {};
    bool replaced{};
    auto key = regionalTerrainGeneration(base, inputs, &replaced, stop);
    if (stop.stop_requested()) return {};
    if (replaced) throw std::runtime_error("Regional elevation input is awaiting verification of a replacement");
    if (!key) return {};
    if (auto connection = takeConnection()) {
        if (stop.stop_requested()) return {};
        try {
            auto cached = connection->read(base.id, *key);
            returnConnection(std::move(connection));
            if (cached && !stop.stop_requested()) {
                return {.tile = std::make_shared<HeightTile>(std::move(*cached)), .persisted = true,
                        .cached = true, .pendingGeneration = {}};
            }
        } catch (const std::exception& error) {
            retry(error);
        }
    }

    std::optional<ResourceReservation> work;
    if (resources_) {
        constexpr auto samples = HeightTile::side * HeightTile::side;
        const auto donors = std::ranges::count_if(inputs.rasters, [](const auto& input) {
            return regionalTerrainProvider(input.raster()) == input.provider;
        });
        const auto donorBytes = static_cast<std::size_t>(donors) * samples * 2 * sizeof(float);
        work = resources_->tryReserve(ResourceKind::elevation, 512 * 1024 + samples * 152 + donorBytes);
        if (!work) throw ResourcePressure("Regional heightfield working memory");
    }
    const auto started = Clock::now();
    bool complete{};
    auto tile = composeRegionalTerrain(base, inputs, stop, &complete, &vocabulary_);
    if (stop.stop_requested()) return {};
    // Keep the resident surface until a replacement generation is verified.
    const auto current = regionalTerrainGeneration(base, inputs, &replaced, stop);
    if (stop.stop_requested()) return {};
    if (current != key || replaced) {
        throw std::runtime_error("Regional elevation inputs changed during normalization");
    }
    if (!complete) throw std::runtime_error("Regional elevation source temporarily unreadable");
    if (!tile) return {};

    RegionalTerrainTile result{.tile = std::move(tile), .pendingGeneration = {}};
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
    const auto milliseconds = static_cast<std::uint32_t>(std::clamp<std::int64_t>(elapsed, 1, 1'000'000));
    if (preparation) {
        result.pendingGeneration = std::move(*key);
        result.reconstructionMilliseconds = milliseconds;
        return result;
    }
    if (auto connection = takeConnection()) {
        try {
            if (!stop.stop_requested()) {
                result.persisted = connection->write(*key, *result.tile, {.reconstructionMilliseconds = milliseconds});
            }
            returnConnection(std::move(connection));
        } catch (const std::exception& error) {
            retry(error);
        }
    }
    return result;
}

void RegionalTerrainStore::persistPrepared(std::span<RegionalTerrainTile* const> prepared, std::stop_token stop) {
    if (stop.stop_requested()) return;
    std::vector<TerrainCacheEntry> entries;
    std::vector<RegionalTerrainTile*> pending;
    for (auto* value : prepared) {
        if (!value->tile || value->pendingGeneration.empty()) continue;
        pending.push_back(value);
        entries.push_back({value->pendingGeneration, *value->tile,
            {.reconstructionMilliseconds = value->reconstructionMilliseconds, .prepared = true}});
    }
    if (entries.empty()) return;

    std::vector<std::uint8_t> admitted(entries.size());
    if (auto connection = takeConnection()) {
        try {
            if (!stop.stop_requested()) (void)connection->writeBatch(entries, admitted);
            returnConnection(std::move(connection));
        } catch (const std::exception& error) {
            retry(error);
        }
    }
    for (std::size_t index = 0; index < pending.size(); ++index) {
        pending[index]->persisted = admitted[index] != 0;
        pending[index]->pendingGeneration.clear();
    }
}

} // namespace chart
