/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_mesh.hpp"
#include "scheduler/scheduler.hpp"

#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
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

// ENC sources relief may use, kept apart from the 2D charts. Deactivating a
// chart for a coarser display band, or evicting its decoded geometry, keeps
// its source here, so relief keeps the finest ENC seen for an area while its
// prepared relief data stays on disk. A new edition of a source replaces the old.
class EncReliefSources {
public:
    // Returns true when the sources changed.
    bool add(const Chart& chart);
    [[nodiscard]] std::span<const EncReliefCell> cells() const { return cells_; }
    // Changes only when cells() changes.
    [[nodiscard]] std::uint64_t generation() const { return generation_; }

private:
    std::vector<EncReliefCell> cells_;
    std::uint64_t generation_{};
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
