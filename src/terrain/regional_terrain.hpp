/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_providers.hpp"
#include "terrain/height_tile.hpp"

#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>

namespace chart {

struct RegionalReliefInputs;
struct ReliefRaster;

// Identifies a provider by validated raster attribution and vertical datum.
[[nodiscard]] std::optional<ReliefProvider> regionalTerrainProvider(const ReliefRaster& raster) noexcept;

[[nodiscard]] const ReliefRaster* regionalTerrainRaster(const RegionalReliefInputs& inputs) noexcept;

// Inventory writes register raster generations from acquisition. Queries reuse
// ancestors and neighboring crops, independently of the viewport and target LOD.
class RegionalTerrainInventory {
public:
    explicit RegionalTerrainInventory(std::filesystem::path cacheDirectory = {},
                                      ReliefProviderSelection providers = defaultReliefProviders());
    ~RegionalTerrainInventory();

    [[nodiscard]] std::vector<TerrainTileId> registerSources(std::span<const RegionalReliefInputs> inputs);
    // Load new metadata and flush registrations. Run on a preparation worker.
    // A catalog that another process holds is left for the next call.
    [[nodiscard]] std::vector<TerrainTileId> refresh(std::stop_token stop = {});
    // Write every registration for a process that opens the same cache later.
    // Waits for other writers and throws if the catalog stays unavailable.
    void save(std::stop_token stop = {});
    [[nodiscard]] RegionalReliefInputs sources(TerrainTileId id) const;
    [[nodiscard]] bool mayContribute(TerrainTileId id) const;
    [[nodiscard]] std::vector<TerrainTileId> detailDomains(Bounds footprint = {}) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The key covers the worldwide payload and the eligible raster generations.
// Calls inspect raw file identities and belong on a preparation worker.
// Empty once `stop` is requested.
[[nodiscard]] std::optional<std::string> regionalTerrainGeneration(
    const HeightTile& world, const RegionalReliefInputs& inputs, bool* replaced = nullptr, std::stop_token stop = {});

// Shared across the composition workers of one regional store. The lock
// is only held while assigning names after all source reads and resampling.
struct RegionalTerrainNames {
    std::mutex mutex;
    NameDictionary names;
};

// Compose the shared Mercator lattice, including the normal halo, using the
// valid observations at each coordinate.
[[nodiscard]] std::shared_ptr<const HeightTile> composeRegionalTerrain(
    const HeightTile& world, const RegionalReliefInputs& inputs, std::stop_token stop = {},
    bool* complete = nullptr, RegionalTerrainNames* vocabulary = nullptr);

// Composes the tiles of a pack like composeRegionalTerrain. Neighboring tiles
// share decoded rasters, up to a limit on their memory, so give the workers of
// one export the same composer and tiles that lie close together.
class PackTerrainComposer {
public:
    explicit PackTerrainComposer(std::size_t maximumRasterBytes = std::size_t{512} << 20);
    ~PackTerrainComposer();

    // Safe to call from several threads.
    [[nodiscard]] std::shared_ptr<const HeightTile> compose(const HeightTile& world, const RegionalReliefInputs& inputs,
                                                           bool& complete);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
