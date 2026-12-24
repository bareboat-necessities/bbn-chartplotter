/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/charts.hpp"

#include <chrono>
#include <unordered_map>

namespace chart {
struct DesiredCharts;
}

namespace chart::loader_detail {

// Value snapshots of loader-owned state. Watchers only read these under the loader mutex.
struct ResidentChart {
    std::string fingerprint;
    Bounds bounds;
    std::optional<ChartMeshPage> page;
    std::uint64_t portrayalRevision;
    std::string packageVersion;
    bool raster{};
    double rasterRequestScale{};
    double rasterSamplingFloor{};
    bool awaitingRefinement{};
};

using ResidentCharts = std::unordered_map<std::string, ResidentChart>;
using RetryTimes = std::unordered_map<std::string, std::chrono::steady_clock::time_point>;
using LocalCells = std::unordered_map<std::string, const ChartInventoryCell*>;

bool overlapsWrapped(Bounds area, Bounds other, double period);
bool navigationVector(std::string_view id);
unsigned idleMeshJobs(unsigned workers, std::chrono::steady_clock::duration quiet);
bool canWarmOsea(const OseaSlice& slice, std::size_t budget);
bool canQueueChart(std::span<const Chart> pending, const Chart& chart);
bool usesOseaPreview(const ChartSources& sources, const std::string& id);
std::vector<NoaaViewport> vectorZoomViews(const NoaaViewport& view, int direction);
bool needsOseaRefinement(const Chart& chart);
bool covers(const ResidentChart& chart, const NoaaViewport& view);

// Non-owning view for a single selection. The caller keeps the resident map stable.
struct ResidencyView {
    const ResidentCharts& residentCharts;
    std::uint64_t revision;

    bool current(const std::string& cell, const NoaaViewport& view) const;
    bool pinnedOnScreen(const std::string& cell, const NoaaViewport& view) const;
    // A resident sheet can be in view even when its page or scale needs replacing.
    bool anyOnScreen(const NoaaViewport& view) const;
    std::vector<std::string> missing(const NoaaViewSelection& selection, const NoaaViewport& view,
                                     std::span<const std::string> pinned, const RetryTimes& retryAfter) const;
};

// A broader community chart only fills a gap in the view's own band. Leave it
// to the next viewport pass, unless it is pinned or already on screen, so it
// can never hold back a new safety profile for the other charts.
void dropOptionalCoverage(DesiredCharts& desired, const ResidentCharts& residents,
                          const ProviderCatalogue* catalogue, unsigned usageBand);

NoaaMotion updateMotion(NoaaMotion motion, const std::optional<NoaaViewport>& previousView,
                        const NoaaViewport& viewport);
// One representative per in-view waterway package, including at Overview.
std::vector<std::string> inlandViewportDownloads(const ChartSources&, const ChartViewport&,
                                                 std::span<const std::string> visible, const RetryTimes&);
// Cache in-view Peru packages omitted at this scale before nearby predictions.
std::vector<std::string> peruViewportDownloads(const ChartSources&, const ChartViewport&,
                                               std::span<const std::string> visible, const RetryTimes&);
// A small original-tile page at the predicted pan edge or next zoom step.
std::optional<ChartPageRequest> neighborRasterPage(const ChartViewport&, ChartMotion, const ProviderCell&);

// Project one wheel step or the next exposed strips into the raster grid.
std::vector<ChartPageRequest> rasterReadAhead(const NoaaViewport& viewport,
                                              const std::optional<NoaaViewport>& previous);
bool installedOnly(const ChartSources& sources, const std::string& id);
bool snapshotOnly(const ChartSources& sources, const std::string& id);
bool unknownRegionalCell(const ChartSources& sources, const std::string& id);
void assign(ChartSources& destination, const std::vector<std::string>& cells, const LocalCells& localById);

} // namespace chart::loader_detail
