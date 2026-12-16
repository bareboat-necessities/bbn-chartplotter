/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/cached_coverage.hpp"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace chart {

class Renderer;

// Inventory reads happen only at the ends of the camera's zoom range. The
// window thread only installs the latest completed set of outlines.
class CachedCoverageOverlay {
public:
    CachedCoverageOverlay(std::filesystem::path cache, std::shared_ptr<ResourceManager> resources,
                          std::uint32_t wakeEvent);
    bool update(Renderer& renderer, View view, Point size, bool enabled,
                ChartProviderSelection providers);
    // Separate from the cached inventory. These are published KAP extents.
    void setPeruHints(std::vector<Bounds> coverage);
    bool updatePeruHints(Renderer& renderer, View view, Point size, bool enabled);
    [[nodiscard]] bool ready() const { return ready_; }

private:
    void load(std::stop_token stop);

    const std::filesystem::path cache_;
    const std::shared_ptr<ResourceManager> resources_;
    const std::uint32_t wakeEvent_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    ChartProviderSelection providers_;
    bool active_{};
    bool ready_{true};
    bool visible_{};
    std::vector<Bounds> peruCoverage_;
    bool peruHints_{}, peruChanged_{};
    std::size_t revision_{};
    std::optional<Bounds> footprint_;
    std::optional<CoveragePaths> pending_;
    std::jthread worker_;
};

} // namespace chart
