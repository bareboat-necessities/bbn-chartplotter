/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/basemap_sources.hpp"
#include "core/chart.hpp"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace chart {

class ResourceManager;
class WorkerPool;

[[nodiscard]] BasemapResolution basemapResolutionForScale(double denominator,
    std::optional<BasemapResolution> previous = {});

// The installed world pyramid has four increasingly detailed tiers.
// Its selection follows the same scale and hysteresis as the shoreline.
constexpr int worldTerrainZoom(BasemapResolution tier) {
    constexpr std::array zooms{3, 5, 7, 9};
    return zooms.at(static_cast<unsigned>(tier));
}

// Geometry batches stay independent of the nautical chart inventory. Each is
// drawn as a unit so an admitted water fill cannot hide a rejected land mesh.
struct BasemapRenderPage {
    std::shared_ptr<const Chart> geometry;
    bool target{};

    bool operator==(const BasemapRenderPage&) const = default;
};

struct BasemapRenderSet {
    std::vector<BasemapRenderPage> pages;
    bool targetComplete{};

    bool operator==(const BasemapRenderSet&) const = default;
};

class BasemapRuntime {
public:
    BasemapRuntime(WorkerPool& workers, std::filesystem::path cacheDirectory,
                   std::shared_ptr<ResourceManager> resources, bool enabled = true,
                   std::function<void()> wake = {});
    ~BasemapRuntime();

    BasemapRuntime(const BasemapRuntime&) = delete;
    BasemapRuntime& operator=(const BasemapRuntime&) = delete;

    // Call on the UI thread. Metadata probes, SQLite reads and decompression
    // run in the shared pool. A true result changes the renderer's page set.
    bool update(View view, Point logicalViewport, double metresPerDrawablePixel = 0);
    // Online interactive viewers only. Start once, and defer transfers
    // whenever the chart loader has higher-priority work.
    void updateInstallation(bool chartsIdle);
    [[nodiscard]] const BasemapRenderSet& renderSet() const;
    [[nodiscard]] bool usingOsm() const;
    [[nodiscard]] bool settled() const;
    [[nodiscard]] std::string profileReport() const;

    // Keep old geometry until the renderer presents opaque replacement coverage.
    bool confirmPresentation(bool complete = true, std::span<const Chart* const> replaced = {});
    // Try a coarser prepared representation when the visible GPU set cannot fit.
    bool degradeForGpu(std::span<const Chart* const> presented);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
