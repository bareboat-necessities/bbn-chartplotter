/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

namespace chart {

inline constexpr std::string_view terrainStoreCacheDirectory = "normalized-terrain-v1";
inline constexpr std::string_view normalizedTerrainDatabaseName = "world.sqlite3";

struct TerrainStoreStatus {
    std::uint64_t rows{};
    std::uint64_t invalid{};
    std::uint64_t bytes{};
};

struct TerrainPruneResult {
    std::uint64_t rows{};
    std::uint64_t bytes{};
};

// Counts every stored row, including invalid rows identified during verification.
// Bytes include the database and any WAL. Missing stores return an empty status.
// An unreadable database or unsupported schema throws.
[[nodiscard]] TerrainStoreStatus normalizedTerrainStatus(const std::filesystem::path& cacheDirectory, bool verify);

// Explicit maintenance on derived terrain. Reclaims fine tiles first and
// compacts the store. Original worldwide and regional rasters are untouched.
[[nodiscard]] TerrainPruneResult pruneNormalizedTerrain(const std::filesystem::path& cacheDirectory,
                                                         std::uint64_t maximumBytes);

// Persistent normalized tiles, indexed by canonical ID and input generation.
// Give each worker its own connection. Database I/O belongs off the UI thread.
class TerrainStore {
public:
    explicit TerrainStore(const std::filesystem::path& path, std::uint64_t maximumBytes = 128ULL << 20);
    ~TerrainStore();

    TerrainStore(const TerrainStore&) = delete;
    TerrainStore& operator=(const TerrainStore&) = delete;

    // Invalid records are cache misses. Database failures throw.
    [[nodiscard]] std::optional<HeightTile> read(TerrainTileId id, std::string_view generation);

    // The generation identifies the normalization algorithm, source versions,
    // constraints and datum model. Display and navigation settings never enter it.
    // A false return means the write exceeded the configured database capacity.
    [[nodiscard]] bool write(std::string_view generation, const HeightTile& tile);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
