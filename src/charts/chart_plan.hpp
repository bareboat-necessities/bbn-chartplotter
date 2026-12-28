/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

// Chart selection, activation and residency.
//
//   desired   Charts the current view needs: chosen from catalog coverage by
//             display scale and coverage rectangles (selectCoverage).
//   active    Charts the renderer draws, in paint order: the desired charts
//             that are decoded, plus temporary fallbacks (ChartActivation).
//   resident  Decoded charts kept in memory for reuse (ResidentChartCache).
//             Residency never makes a chart visible.
//   on disk   Downloaded archives and prepared meshes, reused across sessions.
//   relief    Regional terrain remains available wherever the active chart
//             coverage fills leave gaps.

#include "core/chart.hpp"
#include "core/navigation.hpp"
#include "core/raster.hpp"
#include "charts/geographic_coverage.hpp"
#include "noaa/noaa_catalog.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace chart {

// ---------------------------------------------------------------------------
// Desired coverage

// More charts than this for one view are reported as truncated coverage. The
// finest bands go first, so what remains still covers the view where coarser
// charts exist. Preparation and residency limits are applied after selection.
inline constexpr std::size_t maxViewportCharts = 512;
// A finer chart is only added for a gap at least this many screen pixels in area.
inline constexpr double minimumGapPixels = 64.0;

[[nodiscard]] bool rasterIdentity(std::string_view cell);

// A chart the catalog can supply for a view.
struct CoverageCandidate {
    std::string id;
    unsigned band{};
    // Coverage rectangles in the request's longitude frame, clipped to the view.
    std::vector<Bounds> footprints;
    // Ranks candidates of one band, nearest first.
    double distance{};
    // False when it cannot be loaded now: not cached while offline, or failed recently.
    bool usable{true};
    // Original polygons in their own WGS84 copies. Coverage holes and excluded
    // polygons are honored when available. Legacy rectangles are approximate.
    std::vector<CoveragePolygon> polygons{};
    bool symbolReachOnly{};
    std::uint32_t compilationScale{};
    std::string name{}; // Short cell name for path-qualified local files.
    bool pianoOnly{}; // Finer OSEA scales at the center, excluded from automatic coverage.
    std::string cell{}; // S-57 or S-101 cell name and issue date.
    std::string issueDate{};
    // The same physical OSEA frame can be installed through several packs.
    std::vector<std::shared_ptr<const std::string>> packRegions{};
};

// The S-57 and S-101 charts of one cell are never drawn together.
struct CellEdition {
    std::string_view id;
    std::string_view cell;
    std::string_view issueDate; // With or without hyphens.
    Bounds bounds;
    bool usable{true};
};

struct EditionChoice {
    std::string sharedCell; // Empty when the cell has no chart in the other standard.
    bool s101{};
    bool replaced{};
};

// Use the newer issue, S-101 on a tie, unless the mariner has chosen the
// other chart or hidden this one. One result per input, or none at all
// when no S-101 chart is present.
[[nodiscard]] std::vector<EditionChoice> chooseEditions(std::span<const CellEdition> charts, const ChartQuilt& quilt);

struct CoverageRequest {
    // Longitude and latitude in degrees. East exceeds 180 across the antimeridian.
    Bounds view;
    // The usage band the display scale calls for.
    unsigned displayBand{};
    // In square degrees. Smaller gaps do not pull in finer charts.
    double minimumGapArea{};
    std::size_t maxCharts{maxViewportCharts};
    std::optional<CoveragePolygon> viewportPolygon{};
    // Set only for the independent raster pass of a scaled viewport.
    double rasterDisplayScale{};
    const ChartQuilt* quilt{};
    std::optional<Point> center{};
};

struct CoverageSelection {
    // Bands up to this one are preferred: the display band, or the coarsest
    // usable band in view if all coverage here is finer.
    unsigned targetBand{};
    // Every usable chart of a preferred band, then finer charts only where the
    // preferred rectangles leave gaps. Coarse bands first. Raster views
    // instead request the finest useful sheet in each part of the view.
    // Community charts fill the remaining gaps, finest first, so a broader
    // tile stays wherever the display band has none.
    std::vector<std::string> charts;
    // Charts that would cover a remaining gap but cannot be loaded now.
    std::vector<std::string> unavailable;
    bool truncated{};
    std::vector<ChartStackEntry> stack{};
};

// The same rule online and offline; only candidate usability differs.
// Polygon coverage is refined after candidate search in the view's world copy.
[[nodiscard]] CoverageSelection selectCoverage(const CoverageRequest& request,
                                               std::span<const CoverageCandidate> candidates,
                                               std::stop_token stop = {});

// ---------------------------------------------------------------------------
// Activation

// One generation of desired charts. Each settled view selection starts a new
// generation; charts loaded for an older one stay resident but only become
// active if a newer generation also wants them.
struct DesiredCharts {
    std::uint64_t generation{};
    unsigned targetBand{};
    // The view these were selected for, if any. Fallbacks must overlap it.
    std::optional<NoaaArea> view;
    // Includes explicitly requested (pinned) cells.
    std::vector<std::string> charts;
    // Explicitly requested cells. They are drawn at any display band.
    std::vector<std::string> pinned;
    // Coverage the selection could not supply: offline cache misses or failures.
    std::vector<std::string> unavailable;
    bool truncated{};
    std::optional<Bounds> meshViewport;
    std::optional<Bounds> rasterViewport{};
    std::optional<View> camera{};
    std::vector<std::string> rasterCells{};
    double rasterMetresPerPixel{};
    double rasterSelectionScale{};
    std::string preview{};
    std::vector<ChartStackEntry> stack{};
    std::shared_ptr<const ChartQuilt> quilt{};
};

[[nodiscard]] DesiredCharts desiredCharts(std::uint64_t generation, const NoaaViewport& viewport,
                                          const NoaaViewSelection& selection,
                                          std::span<const std::string> pinned = {});

// Paint tiers, bottom first. A preferred chart is within the target band; a
// fill chart is finer and only shows where no preferred chart covers; a
// fallback is a previously shown chart kept beneath while coverage is pending.
enum class ChartRole : std::uint8_t { fallback, fill, preferred };

struct ActiveChart {
    const Chart* chart{};
    ChartRole role{ChartRole::preferred};

    bool operator==(const ActiveChart&) const = default;
};

struct ActivePlan {
    operator chart_api::chart::StackSummary() const;
    std::uint64_t generation{};
    unsigned targetBand{};
    // Paint order, bottom first. Ties never depend on arrival order.
    std::vector<ActiveChart> charts;
    // Desired charts that are not decoded yet.
    std::vector<std::string> pending;
    // Needed coverage that cannot be shown: failed, or unavailable when selected.
    std::vector<std::string> missing;
    // Desired charts dropped by the decoded chart memory manager.
    std::vector<std::string> resourceLimited;
    bool truncated{};

    // Loading has finished for this generation. Coverage may still be incomplete.
    [[nodiscard]] bool settled() const { return pending.empty(); }
    [[nodiscard]] bool complete() const {
        return settled() && missing.empty() && resourceLimited.empty() && !truncated;
    }
    [[nodiscard]] std::vector<const Chart*> drawOrder() const;
};

// Decides which resident charts are drawn. Until desired charts are set, every
// resident chart is active: explicit inputs, local files and batch renders
// show all of their charts, coarse to fine as before.
class ChartActivation {
public:
    void addResident(const Chart& chart);
    // Call before the chart is destroyed. It leaves every stored list, the plan included.
    void removeResident(const Chart& chart);
    // Ignores generations older than the current one. Returns true if applied.
    bool setDesired(DesiredCharts desired);
    // Loading the cell failed while `generation` was current.
    void markFailed(const std::string& cell, std::uint64_t generation);
    void markResourceLimited(const std::string& cell, std::uint64_t generation);
    void activatePortrayal(std::uint64_t revision) { portrayalRevision_ = revision; }
    // Recomputes the plan. Returns true when the drawn charts or their order changed.
    // Apply visibility even while an older selection or fallback is resident.
    bool update(ChartProviderSelection providers = {}, const ChartQuilt& quilt = {});

    [[nodiscard]] const ActivePlan& plan() const { return plan_; }
    // Includes explicit inputs even if the offline catalog is missing.
    [[nodiscard]] std::vector<ChartStackEntry> centerStack(Point center, ChartProviderSelection providers,
                                                           const ChartQuilt& quilt = {}) const;
    [[nodiscard]] bool following() const { return desired_.has_value(); }

private:
    std::vector<const Chart*> residents_;
    std::optional<DesiredCharts> desired_;
    std::unordered_map<std::string, std::uint64_t> failures_;
    std::unordered_map<std::string, std::uint64_t> resourceLimits_;
    // Charts active when the current generation began.
    std::vector<const Chart*> previous_;
    std::uint64_t portrayalRevision_{};
    ActivePlan plan_;
};

// ---------------------------------------------------------------------------
// Residency

[[nodiscard]] std::size_t residentBytes(const Chart& chart);
// Reuse the overlapping part while the loader still requires full coverage.
[[nodiscard]] bool chartPageIntersects(const ChartMeshPage& page, Bounds viewport);
// True when all geometry in the chart's intersection with the requested
// viewport is resident. Compare every visible copy in wrapped world space.
[[nodiscard]] bool chartMeshCovers(Bounds chartBounds, const std::optional<ChartMeshPage>& page, Bounds viewport);

// Which decoded charts stay in memory. Pinned inputs stay resident. Remaining
// space goes to the current view in selection order, predicted pan/zoom cells,
// previous view and recently shown cells, in that order.
class ResidentChartCache {
public:
    explicit ResidentChartCache(std::size_t budgetBytes) : budget_(budgetBytes) {}

    void pin(const std::string& cell);
    void add(const std::string& cell, std::size_t bytes);
    // Drop a superseded viewport page before a pressure retry.
    bool retire(const std::string& cell);
    [[nodiscard]] bool contains(const std::string& cell) const { return entries_.contains(cell); }
    void show(const std::vector<std::string>& cells, std::span<const std::string> predicted = {});
    // Replacing the same view's selection preserves its fallback candidates.
    void reselect(const std::vector<std::string>& cells, std::span<const std::string> predicted = {});
    // Keep at most the budget, or the size of the pinned inputs if larger.
    [[nodiscard]] std::vector<std::string> evict();
    // Explicit pressure eviction releases speculative and past viewport residency.
    [[nodiscard]] std::vector<std::string> evictOffscreen(const std::unordered_set<std::string>& displayed = {});
    [[nodiscard]] std::size_t budget() const { return budget_; }
    [[nodiscard]] std::size_t bytes() const { return total_; }
    [[nodiscard]] std::size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::size_t bytes{};
        std::uint64_t shown{};
    };

    std::size_t budget_;
    std::size_t total_{};
    std::uint64_t sequence_{};
    std::unordered_map<std::string, Entry> entries_;
    std::unordered_set<std::string> pinned_;
    std::unordered_map<std::string, std::size_t> current_, previous_, predicted_;
};

// ---------------------------------------------------------------------------
// Drawing

// A chart's drawable tiles in paint order.
struct ChartTiles {
    const Chart* chart{};
    std::vector<const Tile*> tiles;
};

[[nodiscard]] ChartTiles chartTiles(const Chart& chart);

// The flat footprint of a view, for culling. Rotated and tilted views test
// the camera axes as well as the world axes.
class ViewFootprint {
public:
    ViewFootprint(View view, Point size, double marginPixels = 0.0);

    // The world copies of bounds that can reach the view: the nearest and one either side.
    [[nodiscard]] std::array<double, 3> shifts(Bounds bounds) const;
    [[nodiscard]] bool intersects(Bounds bounds, double shift) const;
    // Static portrayal scale limits, independent of chart activation. A probe
    // with a shifted footprint can retain the scale of the original camera.
    [[nodiscard]] bool showsAtScale(const Tile& tile) const {
        return showsAtScale(tile, groundMetresPerPixel_);
    }
    [[nodiscard]] static bool showsAtScale(const Tile& tile, double groundMetresPerPixel) {
        return tile.maxMetersPerPixel == 0 || groundMetresPerPixel <= tile.maxMetersPerPixel;
    }
    [[nodiscard]] const View& view() const { return view_; }
    [[nodiscard]] const Bounds& bounds() const { return footprint_; }

private:
    View view_;
    Bounds footprint_;
    Point half_;
    ViewBasis basis_;
    double groundMetresPerPixel_;
    bool oriented_;
};

// Visits every tile of the active charts that can appear in the view, in
// paint order: charts bottom first, then each chart's world copies and tiles.
// The renderer draws exactly these.
template <class Visit, class Reject = std::nullptr_t>
void forEachVisibleTile(std::span<const ChartTiles* const> charts, const ViewFootprint& footprint, Visit&& visit,
                        std::size_t* culledAtScale = nullptr, Reject&& onScaleRejected = nullptr) {
    for (std::size_t index = 0; index < charts.size(); ++index) {
        const auto& entry = *charts[index];
        const auto& bounds = entry.chart->bounds;
        if (!bounds.valid()) continue;
        // A page can cover part of a moving view. The renderer clips its
        // geometry to the decoded region until the replacement arrives.
        const auto& page = entry.chart->meshPage;
        if (page && !chartPageIntersects(*page, footprint.bounds())) continue;
        for (const double shift : footprint.shifts(bounds)) {
            if (!footprint.intersects(bounds, shift)) continue;
            for (const auto* tile : entry.tiles) {
                if (!footprint.intersects(tile->bounds, shift)) continue;
                if (footprint.showsAtScale(*tile)) {
                    visit(index, *tile, shift);
                } else {
                    if (culledAtScale) ++*culledAtScale;
                    if constexpr (!std::is_same_v<std::remove_cvref_t<Reject>, std::nullptr_t>) {
                        onScaleRejected(index, *tile, shift);
                    }
                }
            }
        }
    }
}

// The chart's coverage fill contains the point, in metres on any world copy.
// A chart without a coverage fill is taken to cover its bounds.
[[nodiscard]] bool coverageContains(const Chart& chart, Point world);
// The chart shown at a point: the topmost active chart whose coverage contains it.
// This is the composition the renderer's paint order produces.
[[nodiscard]] const Chart* chartAt(std::span<const ActiveChart> charts, Point world);

} // namespace chart
