/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_mesh.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace chart {

inline constexpr std::string_view worldReliefCacheDirectory = "world-relief-v1";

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

using WorldReliefMeshes = std::vector<std::shared_ptr<const ReliefMesh>>;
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

struct WorldReliefDownload {
    std::function<void(const std::filesystem::path&, std::stop_token)> install;
    std::chrono::steady_clock::duration retryDelay{std::chrono::minutes(2)};
};

// Bounded, asynchronous Web Mercator tiles derived from the installed
// geographic grid. Their native, uncertain heights are for display only.
class WorldReliefLoader {
public:
    explicit WorldReliefLoader(std::filesystem::path cacheDirectory, std::function<void()> wake = {},
                               bool autoDownload = false);
    WorldReliefLoader(std::filesystem::path cacheDirectory, std::function<void()> wake, WorldReliefDownload download);
    ~WorldReliefLoader();

    bool requestViewport(View view, Point logicalSize, bool enabled);
    [[nodiscard]] std::optional<WorldReliefMeshes> take();
    [[nodiscard]] bool installed() const;
    void wait();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
