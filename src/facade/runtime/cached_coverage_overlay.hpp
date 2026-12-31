/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/cached_coverage.hpp"
#include "charts/chart_viewport.hpp"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace chart {

class Renderer;

// A final scan can finish without changing any lines. Installation failure
// requests a fresh copy from the worker on its next scheduled scan.
struct CoveragePublication {
    std::optional<CoveragePaths> paths;
    bool complete{};
    bool retry{};

    bool publish(std::optional<CoveragePaths> next, bool done) {
        const bool notify = next.has_value() || complete != done;
        if (next) paths = std::move(next);
        complete = done;
        return notify;
    }

    [[nodiscard]] bool ready() const { return complete && !retry && !paths; }
};

// The worker reads cached outlines at the zoom limits and inland waterway
// lines at country scale. The window thread only installs completed paths.
class CachedCoverageOverlay {
public:
    CachedCoverageOverlay(std::filesystem::path cache, std::shared_ptr<ResourceManager> resources,
                          std::function<void()> wake);
    bool update(Renderer& renderer, View view, Point size, bool enabled,
                ChartProviderSelection providers, std::shared_ptr<const ChartQuilt> quilt);
    // Separate from the cached inventory. These are published KAP extents.
    void setPeruHints(std::vector<Bounds> coverage);
    bool updatePeruHints(Renderer& renderer, View view, Point size, bool enabled);
    [[nodiscard]] bool ready() const { return ready_; }

private:
    void load(std::stop_token stop);

    const std::filesystem::path cache_;
    const std::shared_ptr<ResourceManager> resources_;
    const std::function<void()> wake_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    ChartProviderSelection providers_;
    std::shared_ptr<const ChartQuilt> quilt_;
    std::stop_source cancel_;
    bool active_{};
    bool inland_{};
    bool ready_{true};
    bool visible_{};
    std::vector<Bounds> peruCoverage_;
    bool peruHints_{}, peruChanged_{};
    std::size_t revision_{};
    std::optional<Bounds> footprint_;
    CoveragePublication pending_;
    std::jthread worker_;
};

} // namespace chart
