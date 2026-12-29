/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "core/shared_name.hpp"

#include <charconv>
#include <variant>

#include <array>
#include <cmath>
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
    SharedName source, version, datum;
    // Negative values mean the information is unavailable.
    float resolutionMetres{-1.0F};
    float uncertaintyMetres{-1.0F};
    TerrainDatumStatus datumStatus{TerrainDatumStatus::approximate};
    float effectiveResolutionMetres{-1.0F};
    bool operator==(const TerrainTileProvenance&) const = default;
};

// Regional generation hashes are numeric. Opaque world source identities
// retain their complete text, including prefixes and leading zeros.
class TerrainGeneration {
    std::variant<SharedName, std::uint64_t> id_;
public:
    TerrainGeneration() = default;
    TerrainGeneration(std::uint64_t id) : id_(id) {}
    TerrainGeneration(SharedName name) : id_(std::move(name)) {}
    TerrainGeneration(const std::string& name) : id_(SharedName(name)) {}
    TerrainGeneration(const char* name) : id_(SharedName(name)) {}
    bool empty() const { return id_.index() == 0 && std::get<0>(id_).empty(); }
    std::size_t storageBytes() const { return id_.index() ? 0 : std::get<0>(id_).storageBytes(); }
    std::string text() const {
        return id_.index() ? std::to_string(std::get<1>(id_)) : std::get<0>(id_).text();
    }
    bool operator==(const TerrainGeneration& other) const {
        return id_.index() == other.id_.index() ? id_ == other.id_ : text() == other.text();
    }
    bool operator==(const std::string& other) const {
        return id_.index() ? text() == other : std::get<0>(id_) == other;
    }
    bool validLength(std::size_t limit) const {
        return !empty() && (id_.index() ? limit >= 20 : std::get<0>(id_).size() <= limit);
    }
    static TerrainGeneration decode(std::string_view text) {
        std::uint64_t id{};
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, id);
        if (parsed.ec == std::errc{} && parsed.ptr == end && (text.size() == 1 || text.front() != '0')) return id;
        return SharedName(text);
    }
};

struct TerrainSourceContribution {
    SharedName source;
    TerrainGeneration generation;
    SharedName datum;
    float nativeResolutionMetres{-1.0F};
    float uncertaintyMetres{-1.0F};
    TerrainDatumStatus datumStatus{TerrainDatumStatus::approximate};
    std::uint16_t sampleCount{};
    bool operator==(const TerrainSourceContribution&) const = default;
};

// Two bits per sample. Classification is independent of signed elevation.
template<std::size_t Count>
class TerrainSurfaces {
    std::array<std::uint8_t, (Count + 3) / 4> packed_{};
    struct Reference {
        std::uint8_t& byte;
        unsigned shift;
        operator TerrainSurface() const { return static_cast<TerrainSurface>((byte >> shift) & 3); }
        void operator=(TerrainSurface value) {
            if (value > TerrainSurface::drying) throw std::invalid_argument("Invalid terrain surface");
            byte = (byte & ~(3U << shift)) | (static_cast<unsigned>(value) << shift);
        }
        void operator=(const Reference& other) { *this = static_cast<TerrainSurface>(other); }
    };
public:
    static constexpr std::size_t size() { return Count; }
    bool operator==(const TerrainSurfaces&) const = default;
    TerrainSurface operator[](std::size_t i) const {
        return static_cast<TerrainSurface>((packed_[i / 4] >> (2 * (i % 4))) & 3);
    }
    Reference operator[](std::size_t i) { return {packed_[i / 4], 2U * unsigned(i % 4)}; }
    void fill(TerrainSurface value) {
        for (std::size_t i = 0; i < Count; ++i) (*this)[i] = value;
    }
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
    TerrainSurfaces<side * side> classification{};
    // Optional mapping from each observation to its primary contributing source.
    // An unknown index has no source attribution.
    std::vector<TerrainSourceContribution> contributions;
    std::vector<std::uint8_t> sampleSources;
    float maximumError{}; // Maximum geometric approximation error, in metres.
    TerrainTileProvenance provenance;
    TerrainLandRefinement landRefinement{TerrainLandRefinement::none};

    // Display-only subdivision. Contributors inherited from the coarser
    // parent precede any chart observations appended on the fine grid.
    std::uint8_t interpolatedSources{};
    // Keep the signed fractional part out of the integer DEM cache. The
    // fourth byte of a terrain texel carries it through to the renderer.
    std::vector<std::int8_t> residualCentimetres;

    // Unsigned distance from charted land edges in 1/40 grid intervals.
    // Zero means use elevation for the shoreline, as on a regular DEM.
    std::vector<std::uint8_t> shoreDistances;
    // Inland charts can use a nonzero water level, e.g. IGLD85.
    // Only these tiles need a second plane in the GPU texture.
    std::vector<float> shorePlanes;
    float shorePlane(std::size_t i) const {
        return shorePlanes.empty() ? 0 : shorePlanes[i];
    }
    std::uint8_t shoreDistance(std::size_t i) const {
        return shoreDistances.empty() ? 0 : shoreDistances[i];
    }

    double displayElevation(std::size_t i) const {
        return elevations[i] + (residualCentimetres.empty() ? 0.0 : residualCentimetres[i] * 0.01);
    }
    // Chart symbols float at display zero. Use the same local origin
    // for the bed, the banks, the LOD error and the CPU overlay sampler.
    // Source heights and survey attribution remain in their original datum.
    [[nodiscard]] double reliefElevation(std::size_t i) const {
        const double z = displayElevation(i);
        if (shorePlanes.empty() || !shorePlanes[i] || elevations[i] == noData) return z;
        return std::round((z - shorePlanes[i]) * 100) * .01;
    }
    void setDisplayElevation(std::size_t i, double metres) {
        elevations[i] = static_cast<std::int16_t>(std::lround(metres));
        const auto residual = std::lround((metres - elevations[i]) * 100);
        if (residual && residualCentimetres.empty()) residualCentimetres.resize(elevations.size());
        if (!residualCentimetres.empty()) residualCentimetres[i] = static_cast<std::int8_t>(residual);
    }

    // Local coordinates put the upper-left interior sample at (0, 0).
    [[nodiscard]] static constexpr std::size_t sampleIndex(int column, int row) {
        return static_cast<std::size_t>((row + halo) * side + column + halo);
    }

    std::uint8_t sampleSource(std::size_t i) const {
        if (!sampleSources.empty()) return sampleSources[i];
        return contributions.size() == 1 && elevations[i] != noData ? 0 : unknownSource;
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

[[nodiscard]] float terrainGeometricError(const HeightTile& tile);

} // namespace chart
