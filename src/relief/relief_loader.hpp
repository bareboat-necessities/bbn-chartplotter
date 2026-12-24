/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_providers.hpp"
#include "relief/terrain_constraints.hpp"
#include "scheduler/scheduler.hpp"

#include <array>
#include <chrono>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

class WorkerPool;
class ResourceManager;

// A square in the standard Web Mercator grid. X wraps, Y increases southward.
struct ReliefTile {
    int zoom{};
    int x{};
    int y{};
    auto operator<=>(const ReliefTile&) const = default;
};

struct ReliefSelection {
    std::vector<ReliefTile> visible;
    std::vector<ReliefTile> nearby;
};

[[nodiscard]] Bounds reliefTileBounds(ReliefTile tile);
[[nodiscard]] ReliefSelection selectReliefTiles(View view, Point logicalSize, unsigned prefetchNm);

struct ReliefUpdate {
    std::vector<ReliefTile> visible;
    bool ready{}; // Visible provider probes and currently eligible transfers have settled.
    std::size_t resourceLimited{};
    std::size_t normalized{}; // Regional heightfields persisted in headless preparation.

    bool operator==(const ReliefUpdate&) const = default;
};

// The vertical datum a 3DEP catalogue response gives for a verified DEM mosaic.
[[nodiscard]] std::optional<VerticalDatum> usgsCatalogueDatum(std::string_view response);

using ReliefDownload =
    std::function<void(std::string_view url, const std::filesystem::path& destination, std::stop_token stop)>;
using ReliefDownloadProgress = std::function<void(std::size_t completed, std::size_t total, std::string_view message)>;

// Cache raw rasters and their provider metadata around the geographic center.
void downloadReliefRasters(Point geographicCenter, double radiusNm, const std::filesystem::path& cache,
                           bool offline, const ResourceManager* resources,
                           const ReliefDownloadProgress& progress = {}, std::stop_token stop = {},
                           const ReliefDownload& download = {}, const ReliefDownload& metadata = {},
                           ReliefProviderSelection providers = defaultReliefProviders());

// The WGS84 bbox spans the antimeridian when west is greater than east.
void downloadReliefRasters(Bounds geographicArea, const std::filesystem::path& cache,
                           bool offline, const ResourceManager* resources,
                           const ReliefDownloadProgress& progress = {}, std::stop_token stop = {},
                           const ReliefDownload& download = {}, const ReliefDownload& metadata = {},
                           ReliefProviderSelection providers = defaultReliefProviders());

// Plan all pack windows together so overlapping boxes share each provider tile.
struct PackReliefPlan {
    std::size_t windows{}, requests{}, unique{};
    std::array<std::vector<ReliefTile>, reliefProviderCount> tiles;
};
PackReliefPlan planPackRelief(std::span<const Bounds> areas);
// Move the GEBCO tiles of a large plan to separate plans for other processes.
// GDAL reads and writes NetCDF under one lock per process. Tiles that share a
// source window stay together. A small plan stays whole and returns nothing.
std::vector<PackReliefPlan> splitPackGebco(PackReliefPlan& plan, unsigned processes);
void downloadPackRelief(PackReliefPlan plan, const std::filesystem::path& cache,
                        const ReliefDownloadProgress& progress);

struct ReliefPreparationResult {
    std::size_t ready{}; // Successfully persisted or reopened regional heightfields.
    std::size_t total{}; // Distinct cached raw anchors.
    std::size_t skipped{}; // Valid but incomplete or unsupported visual inputs.
    std::size_t built{};
    std::size_t reused{};
    std::size_t failed{};
};

// With no explicit filter, prewarm every installed provider, including
// sources that are disabled for automatic downloads.
inline constexpr auto allCachedReliefProviders = [] {
    ReliefProviderSelection providers{};
    providers.fill(true);
    return providers;
}();

[[nodiscard]] ReliefPreparationResult prepareCachedRelief(WorkerPool& preparation, const std::filesystem::path& cache,
    std::shared_ptr<ResourceManager> resources,
    const ReliefDownloadProgress& progress = {}, std::stop_token stop = {},
    ReliefProviderSelection providers = allCachedReliefProviders);

struct RegionalReliefRaster {
    ReliefProvider provider;
    RegionalReliefRaster(ReliefProvider source, ReliefRaster raster)
        : provider(source), record_(std::make_shared<const ReliefRaster>(std::move(raster))) {}
    const ReliefRaster& raster() const { return *record_; }
    const std::filesystem::path& path() const { return record_->path; }
    bool operator==(const RegionalReliefRaster& other) const {
        return provider == other.provider && (record_ == other.record_ || raster() == other.raster());
    }

private:
    std::shared_ptr<const ReliefRaster> record_;
};

struct RegionalReliefInputs {
    ReliefTile tile;
    std::vector<RegionalReliefRaster> rasters; // Higher-priority sources first.
    bool charted{};

    bool operator==(const RegionalReliefInputs&) const = default;
};

using RegionalReliefCoverage = std::vector<RegionalReliefInputs>;

// GEBCO and previously downloaded ETOPO both supply the visual global fallback.
[[nodiscard]] constexpr ReliefProviderSelection readableReliefProviders(ReliefProviderSelection providers) {
    if (providers[static_cast<std::size_t>(ReliefProvider::gebco)]) {
        providers[static_cast<std::size_t>(ReliefProvider::etopo)] = true;
    }
    return providers;
}

struct ReliefRasterSource {
    ReliefDownload download{};
    std::chrono::steady_clock::duration retry{std::chrono::seconds(30)};
    ReliefProviderSelection providers{defaultReliefProviders()};
    bool prewarmHeightfields{};
};

class ReliefLoader {
public:
    // Wake callbacks run on the acquiring worker and should post a host event.
    ReliefLoader(WorkerPool& preparation, std::filesystem::path cacheDirectory,
                 bool offline, bool viewportOnly, unsigned prefetchNm, std::function<void()> wake = {},
                 ReliefRasterSource rasters = {}, std::shared_ptr<ResourceManager> resources = {});
    ~ReliefLoader();

    // Updates the active chart set on the canvas thread.
    void setCharts(std::span<const std::shared_ptr<const Chart>> charts);
    bool requestViewport(View view, Point logicalSize, Activity charts, bool enabled);
    [[nodiscard]] std::optional<ReliefUpdate> take();
    [[nodiscard]] std::shared_ptr<const RegionalReliefCoverage> takeTerrainInputs();
    void wait();

private:
    friend ReliefPreparationResult prepareCachedRelief(WorkerPool&, const std::filesystem::path&,
        std::shared_ptr<ResourceManager>, const ReliefDownloadProgress&,
        std::stop_token, ReliefProviderSelection);
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
