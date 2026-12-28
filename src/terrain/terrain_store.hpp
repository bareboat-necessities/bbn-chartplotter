/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/terrain_lod.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace chart {

inline constexpr std::string_view terrainStoreCacheDirectory = "normalized-terrain-v5";
inline constexpr std::string_view normalizedTerrainDatabaseName = "world.sqlite3";

// Query the shared index without opening a SQLite connection.
[[nodiscard]] bool installedRegionalTerrain(TerrainTileId id);
[[nodiscard]] std::shared_ptr<const HeightTile> installedTerrain(TerrainTileId id);

// Display lookup pairs regional terrain with its active vector chart.
// Raw installedTerrain remains available for archive verification.
[[nodiscard]] std::shared_ptr<const HeightTile> installedDisplayTerrain(
    TerrainTileId id, std::filesystem::path& chart);
[[nodiscard]] std::shared_ptr<const HeightTile> installedWorldTerrain(TerrainTileId id);

struct TerrainStoreStatus {
    std::uint64_t rows{};
    std::uint64_t invalid{};
    std::uint64_t bytes{};
};

struct TerrainPruneResult {
    std::uint64_t rows{};
    std::uint64_t bytes{};
};

struct TerrainCacheWrite {
    std::uint32_t reconstructionMilliseconds{};
    bool prepared{};
    // Reserved for the finest packaged fallback no deeper than level one.
    bool protectFallback{};
};

// The compressed samples of one tile. Encoding is most of the cost of a write
// and needs no store, so a producer can do it on its own threads.
enum class TerrainLayout { cache, pack };
inline constexpr std::string_view terrainPackGeneration = "bbn-pack-v5";

class TerrainSamples {
public:
    explicit TerrainSamples(const HeightTile& tile, TerrainLayout layout = TerrainLayout::cache);

private:
    friend class TerrainStore;
    TerrainLayout layout_;
    std::vector<std::uint8_t> bytes_;
};

struct TerrainCacheEntry {
    std::string_view generation;
    const HeightTile& tile;
    TerrainCacheWrite retention;
    const TerrainSamples* samples{}; // From this same tile. Encoded by the store if absent.
};

struct TerrainCertificateEntry {
    std::string generation;
    TerrainTileId id;
    TerrainSurfaceApproximation error;
};

// Use a locking SQLite snapshot if a writer can start during inspection.
// Passive inspection avoids creating sidecars on a quiescent store.
enum class TerrainInspection { passive, concurrent };

// Counts every stored row, including invalid rows identified during verification.
// Bytes include the database and any WAL. Missing stores return an empty status.
// An unreadable database or unsupported schema throws.
[[nodiscard]] TerrainStoreStatus normalizedTerrainStatus(
    const std::filesystem::path& cacheDirectory, bool verify,
    TerrainInspection mode = TerrainInspection::passive);

// Explicit maintenance on derived terrain. Reclaims low-retention tiles and
// compacts the store. Original worldwide and regional rasters are untouched.
[[nodiscard]] TerrainPruneResult pruneNormalizedTerrain(const std::filesystem::path& cacheDirectory,
                                                         std::uint64_t maximumBytes);

// Read the five canonical coarse tiles shipped with the matching raw raster.
// The asset is immutable and is never copied into the writable cache.
[[nodiscard]] std::vector<HeightTile> readPackagedTerrain(const std::filesystem::path& path,
                                                         std::string_view generation);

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
    // A false return means the cache could not admit the tile within its limits.
    [[nodiscard]] bool write(std::string_view generation, const HeightTile& tile,
                             TerrainCacheWrite retention = {});

    // Persist prepared tiles in bounded transactions. Returns the number admitted.
    // An optional flag for each entry records which writes committed.
    [[nodiscard]] std::size_t writeBatch(std::span<const TerrainCacheEntry> entries,
                                         std::span<std::uint8_t> admitted = {});

    // Metadata is independent of heightfield cache eviction. Only the
    // caller's current preferred source generation can contribute an edge.
    void readCertificates(TerrainErrorCertificates& certificates);
    [[nodiscard]] bool writeCertificates(std::span<const TerrainCertificateEntry> entries);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
