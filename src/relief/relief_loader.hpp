/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_providers.hpp"
#include "relief/terrain_constraints.hpp"
#include "scheduler/scheduler.hpp"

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

struct EncReliefCell {
    std::string name;
    Bounds bounds;
    EncSource source;
    std::uint32_t compilationScale{};
    std::uint32_t usageBand{};
    std::shared_ptr<const DatasetGeneration> generation{};

    bool operator==(const EncReliefCell&) const = default;
};

// Track known nautical coverage independently of decoded chart residency.
// Charted areas retain their authoritative portrayal while visual terrain loads.
class EncReliefSources {
public:
    bool add(const Chart& chart);
    void assign(std::span<const Chart* const> charts);
    [[nodiscard]] std::span<const EncReliefCell> cells() const { return cells_; }
    [[nodiscard]] std::uint64_t generation() const { return generation_; }

private:
    std::vector<EncReliefCell> cells_;
    std::uint64_t generation_{};
};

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

struct ReliefPreparationResult {
    std::size_t ready{}; // Successfully persisted or reopened regional heightfields.
    std::size_t total{}; // Distinct cached raw anchors.
    std::size_t skipped{}; // Valid charted, incomplete or unsupported visual inputs.
    std::size_t normalized{}; // Kept with the regional preparation totals.
};

[[nodiscard]] ReliefPreparationResult prepareCachedRelief(WorkerPool& preparation, const std::filesystem::path& cache,
    std::span<const EncReliefCell> cells, std::shared_ptr<ResourceManager> resources,
    const ReliefDownloadProgress& progress = {}, std::stop_token stop = {},
    ReliefProviderSelection providers = defaultReliefProviders());

struct RegionalReliefRaster {
    ReliefProvider provider;
    ReliefRaster raster;

    bool operator==(const RegionalReliefRaster&) const = default;
};

struct RegionalReliefInputs {
    ReliefTile tile;
    std::vector<RegionalReliefRaster> rasters; // Higher-priority sources first.
    bool charted{};

    bool operator==(const RegionalReliefInputs&) const = default;
};

using RegionalReliefCoverage = std::vector<RegionalReliefInputs>;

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

    bool requestViewport(View view, Point logicalSize, Activity charts, bool enabled,
                         std::span<const EncReliefCell> encCells = {});
    bool requestViewport(View view, Point logicalSize, Activity charts, bool enabled,
                         const EncReliefSources& encSources);
    [[nodiscard]] std::optional<ReliefUpdate> take();
    [[nodiscard]] std::shared_ptr<const RegionalReliefCoverage> takeTerrainInputs();
    void wait();
    void cancel();

private:
    friend ReliefPreparationResult prepareCachedRelief(WorkerPool&, const std::filesystem::path&,
        std::span<const EncReliefCell>, std::shared_ptr<ResourceManager>, const ReliefDownloadProgress&,
        std::stop_token, ReliefProviderSelection);
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
