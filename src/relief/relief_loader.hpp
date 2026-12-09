/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_mesh.hpp"
#include "scheduler/scheduler.hpp"

#include <compare>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace chart {

class WorkerPool;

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
    std::vector<std::pair<ReliefTile, std::shared_ptr<const ReliefMesh>>> meshes;
    bool ready{};
};

struct EncReliefCell {
    std::string name;
    Bounds bounds;
    EncSource source;
    std::uint32_t compilationScale{};
    std::uint32_t usageBand{};
};

class ReliefLoader {
public:
    ReliefLoader(WorkerPool& preparation, std::filesystem::path cacheDirectory,
                 bool offline, bool viewportOnly,
                 unsigned prefetchNm, std::function<void()> wake = {});
    ~ReliefLoader();

    // Returns true when the set of visible tiles changes. Missing rasters for
    // visible tiles download unless visible chart work is outstanding; nearby
    // tiles wait until the chart loader is idle.
    bool requestViewport(View view, Point logicalSize, Activity charts, bool enabled,
                         std::span<const EncReliefCell> encCells = {});
    [[nodiscard]] std::optional<ReliefUpdate> take();
    void wait();
    void cancel();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
