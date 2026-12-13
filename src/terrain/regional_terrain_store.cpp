/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/regional_terrain_store.hpp"

#include "relief/relief_loader.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/regional_terrain.hpp"

#include <algorithm>
#include <iostream>
#include <utility>

namespace chart {

RegionalTerrainStore::RegionalTerrainStore(const std::filesystem::path& cacheDirectory,
                                           std::shared_ptr<const ResourceManager> resources)
    : path_(cacheDirectory.empty() ? std::filesystem::path{} :
            cacheDirectory / terrainStoreCacheDirectory / normalizedTerrainDatabaseName),
      resources_(std::move(resources)) {}

RegionalTerrainTile RegionalTerrainStore::load(const HeightTile& base, const RegionalReliefInputs& inputs,
                                                std::stop_token stop) {
    const std::lock_guard lock(mutex_);
    if (stop.stop_requested()) return {};
    const auto key = regionalTerrainGeneration(base, inputs);
    if (!key) return {};
    if (!openAttempted_ && !path_.empty()) {
        openAttempted_ = true;
        try {
            store_ = std::make_unique<TerrainStore>(path_);
        } catch (const std::exception& error) {
            std::clog << "Regional terrain store: " << error.what() << '\n';
        }
    }
    try {
        if (store_) {
            if (auto cached = store_->read(base.id, *key)) {
                return {std::make_shared<HeightTile>(std::move(*cached)), true, true};
            }
        }
    } catch (const std::exception& error) {
        std::clog << "Regional terrain cache: " << error.what() << '\n';
        store_.reset();
    }

    std::optional<ResourceReservation> work;
    if (resources_) {
        constexpr auto samples = HeightTile::side * HeightTile::side;
        const auto donors = std::ranges::count_if(inputs.rasters, [](const auto& input) {
            return regionalTerrainProvider(input.raster) == input.provider;
        });
        const auto donorBytes = static_cast<std::size_t>(donors) * samples * sizeof(float);
        work = resources_->tryReserve(ResourceKind::elevation, 512 * 1024 + samples * 152 + donorBytes);
        if (!work) throw ResourcePressure("Regional heightfield working memory");
    }
    auto tile = composeRegionalTerrain(base, inputs, stop);
    if (!tile || stop.stop_requested()) return {};
    // A download may be replaced while the normalizer is trying its donors.
    // Recheck the full input set before publishing or persisting the result.
    if (regionalTerrainGeneration(base, inputs) != key) return {};
    bool persisted = false;
    try {
        if (store_) persisted = store_->write(*key, *tile);
    } catch (const std::exception& error) {
        std::clog << "Regional terrain cache: " << error.what() << '\n';
        store_.reset();
    }
    return {std::move(tile), persisted, false};
}

} // namespace chart
