/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string_view>
#include <vector>

namespace chart {

inline constexpr std::string_view worldReliefCacheDirectory = "world-relief-v1";
// Native GEBCO source identifiers. Only pack exports keep the complete grid.
inline constexpr std::string_view worldIdentifierGrid = "gebco-2026-types.nc";

enum class WorldReliefResolution { coarse, medium, full };

WorldReliefResolution parseWorldReliefResolution(std::string_view value);
std::string_view worldReliefResolutionName(WorldReliefResolution resolution);

struct WorldReliefLevel {
    WorldReliefResolution resolution;
    std::uint64_t bytes;
    int columns{}, rows{};
    double arcSeconds{};
    bool valid{};
    bool partial{};
    bool staged{};
};

using WorldReliefProgress = std::function<void(WorldReliefResolution, std::uint64_t, std::uint64_t)>;

// Installs each resolution up to the requested one. Coarse data are published
// first and remain usable while larger levels are being downloaded.
void installWorldRelief(const std::filesystem::path& cache, WorldReliefResolution resolution,
                        bool offline, bool refresh, const WorldReliefProgress& progress = {},
                        std::stop_token stop = {});

// Imports a signed-metre, north-up regular WGS84 grid, with data from pole to
// pole and 360 degrees of longitude. Caller supplies source attribution.
void importWorldRelief(const std::filesystem::path& cache, WorldReliefResolution resolution,
                       const std::filesystem::path& source);

std::vector<WorldReliefLevel> worldReliefStatus(const std::filesystem::path& cache, bool verify = false);

[[nodiscard]] std::optional<WorldReliefLevel> packagedWorldReliefStatus(bool verify = false);

} // namespace chart
