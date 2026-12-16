/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/loader_selection.hpp"
#include "charts/chart_plan.hpp"
#include "core/raster.hpp"

#include <algorithm>
#include <cmath>

namespace chart::loader_detail {

bool overlapsWrapped(Bounds area, Bounds other, double period) {
    const auto shift = std::round((area.center().x - other.center().x) / period) * period;
    return area.intersects({other.west + shift, other.south, other.east + shift, other.north});
}

bool covers(const ResidentChart& chart, const NoaaViewport& view) {
    if (!view.meshViewport) return true;
    const auto& request = *view.meshViewport;
    const auto required = chart.raster ? request.rasterRequired.value_or(request.required) : request.required;
    return chartMeshCovers(chart.bounds, chart.page, required) &&
        (!chart.raster || sameRasterScale(chart.rasterRequestScale, request.metresPerPixel, chart.rasterSamplingFloor));
}

bool ResidencyView::current(const std::string& cell, const NoaaViewport& view) const {
    const auto found = residentCharts.find(cell);
    return found != residentCharts.end() && !found->second.awaitingFilter &&
        (found->second.raster || found->second.portrayalRevision == revision) &&
        covers(found->second, view);
}

bool ResidencyView::pinnedOnScreen(const std::string& cell, const NoaaViewport& view) const {
    const auto found = residentCharts.find(cell);
    return found != residentCharts.end() && (!view.meshViewport ||
        overlapsWrapped(view.meshViewport->required, found->second.bounds, worldWidth));
}

std::vector<std::string> ResidencyView::missing(const NoaaViewSelection& selection, const NoaaViewport& view,
                                                std::span<const std::string> pinned, const RetryTimes& retryAfter) const {
    std::vector<std::string> cells;
    for (const auto& cell : selection.visible) {
        if (!current(cell, view)) cells.push_back(cell);
    }
    for (const auto& cell : pinned) {
        if (pinnedOnScreen(cell, view) && !current(cell, view) && !retryAfter.contains(cell) &&
            std::ranges::find(cells, cell) == cells.end()) cells.push_back(cell);
    }
    return cells;
}

NoaaMotion updateMotion(NoaaMotion motion, const std::optional<NoaaViewport>& previousView,
                        const NoaaViewport& viewport) {
    // Track the direction of travel and zoom to rank prefetch candidates.
    if (previousView && previousView->center && viewport.center) {
        const auto [longitude, latitude] = *viewport.center;
        const double east = std::remainder(longitude - previousView->center->first, 360.0) *
                            std::cos(latitude * 0.017453292519943295);
        const double north = latitude - previousView->center->second;
        const double span = viewport.area.north - viewport.area.south;
        const double previousSpan = previousView->area.north - previousView->area.south;
        if (std::hypot(east, north) > 4 * span) {
            motion = {}; // A jump, not a pan.
        } else {
            motion.east = 0.6 * east + 0.4 * motion.east;
            motion.north = 0.6 * north + 0.4 * motion.north;
        }
        motion.zoom = span < previousSpan * 0.9 ? 1 : span > previousSpan * 1.1 ? -1 : 0;
    }
    return motion;
}

bool installedOnly(const ChartSources& sources, const std::string& id) {
    if (!sources.providerCatalogue) return false;
    const auto found = sources.providerCatalogue->find(id);
    return found != sources.providerCatalogue->end() && found->second.installedOnly();
}

bool snapshotOnly(const ChartSources& sources, const std::string& id) {
    if (!sources.providerCatalogue) return false;
    const auto found = sources.providerCatalogue->find(id);
    return found != sources.providerCatalogue->end() && found->second.snapshotOnly();
}

bool unknownRegionalCell(const ChartSources& sources, const std::string& id) {
    return id.find(':') != std::string::npos &&
        (!sources.providerCatalogue || !sources.providerCatalogue->contains(id));
}

void assign(ChartSources& destination, const std::vector<std::string>& cells, const LocalCells& localById) {
    destination.noaaCells.clear();
    destination.remoteCells.clear();
    destination.localCells.clear();
    for (const auto& cell : cells) {
        if (const auto local = localById.find(cell); local != localById.end()) {
            destination.localCells.push_back(local->second);
        } else if (destination.providerCatalogue && destination.providerCatalogue->contains(cell)) {
            destination.remoteCells.push_back(cell);
        } else {
            destination.noaaCells.push_back(cell);
        }
    }
}

} // namespace chart::loader_detail
