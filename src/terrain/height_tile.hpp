/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace chart {

// Web Mercator quadtree, with canonical x eastward and y southward from
// the northwest corner. World copies share the same stored tile.
struct TerrainTileId {
    int zoom{}, x{}, y{};
    auto operator<=>(const TerrainTileId&) const = default;
};

inline constexpr int maximumTerrainZoom = 24;

[[nodiscard]] constexpr bool validTerrainTileId(TerrainTileId id) {
    if (id.zoom < 0 || id.zoom > maximumTerrainZoom) return false;
    const int count = 1 << id.zoom;
    return id.x >= 0 && id.x < count && id.y >= 0 && id.y < count;
}

enum class TerrainSurface : std::uint8_t { unknown, land, water, drying };
enum class TerrainLandRefinement : std::uint8_t { none, copernicus30, copernicus90 };

// Approximate and unavailable samples are visual only. Native samples are
// referenced to their identified source datum, transformed samples to the
// identified destination datum.
enum class TerrainDatumStatus : std::uint8_t { approximate, native, transformed, unavailable };

struct TerrainTileProvenance {
    std::string source, version, datum;
    // Negative values mean the information is unavailable.
    float resolutionMetres{-1.0F};
    float uncertaintyMetres{-1.0F};
    TerrainDatumStatus datumStatus{TerrainDatumStatus::approximate};
    float effectiveResolutionMetres{-1.0F};
    bool operator==(const TerrainTileProvenance&) const = default;
};

struct TerrainSourceContribution {
    std::string source, generation, datum;
    float nativeResolutionMetres{-1.0F};
    float uncertaintyMetres{-1.0F};
    TerrainDatumStatus datumStatus{TerrainDatumStatus::approximate};
    std::uint16_t sampleCount{};
    bool operator==(const TerrainSourceContribution&) const = default;
};

struct HeightTile {
    static constexpr int intervals = 32;
    static constexpr int halo = 1;
    static constexpr int side = intervals + 1 + 2 * halo;
    static constexpr auto noData = std::numeric_limits<std::int16_t>::min();
    static constexpr std::uint8_t unknownSource = std::numeric_limits<std::uint8_t>::max();
    static constexpr std::size_t maximumContributors = 32;

    TerrainTileId id;
    // Signed metres, positive upward. Row-major from north to south,
    // including a one-sample halo on every side.
    std::array<std::int16_t, side * side> elevations = [] {
        std::array<std::int16_t, side * side> samples{};
        samples.fill(noData);
        return samples;
    }();
    std::array<TerrainSurface, side * side> classification{};
    // Optional mapping from each observation to its primary contributing source.
    // An unknown index has no source attribution.
    std::vector<TerrainSourceContribution> contributions;
    std::vector<std::uint8_t> sampleSources;
    float maximumError{}; // Maximum geometric approximation error, in metres.
    TerrainTileProvenance provenance;
    TerrainLandRefinement landRefinement{TerrainLandRefinement::none};

    // Local coordinates put the upper-left interior sample at (0, 0).
    [[nodiscard]] static constexpr std::size_t sampleIndex(int column, int row) {
        return static_cast<std::size_t>((row + halo) * side + column + halo);
    }

    bool operator==(const HeightTile&) const = default;
};

// Both sides of a shared edge compute from the same integer lattice
// coordinate. A parent sample also coincides with every second child sample.
[[nodiscard]] constexpr Point terrainTileSample(TerrainTileId id, int column, int row) {
    if (!validTerrainTileId(id)) return {};
    const double count = (1 << id.zoom) * HeightTile::intervals;
    const double x = (id.x * HeightTile::intervals + column) / count;
    const double y = (id.y * HeightTile::intervals + row) / count;
    return {(x - 0.5) * worldWidth, (0.5 - y) * worldWidth};
}

[[nodiscard]] constexpr Bounds terrainTileBounds(TerrainTileId id) {
    const auto northwest = terrainTileSample(id, 0, 0);
    const auto southeast = terrainTileSample(id, HeightTile::intervals, HeightTile::intervals);
    return {northwest.x, southeast.y, southeast.x, northwest.y};
}

} // namespace chart
