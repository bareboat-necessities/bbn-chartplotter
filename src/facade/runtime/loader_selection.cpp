/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/loader_selection.hpp"
#include "charts/chart_plan.hpp"
#include "core/raster.hpp"
#include "downloader/osea_catalog.hpp"
#include "downloader/peru_raster_catalog.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>

namespace chart::loader_detail {

bool overlapsWrapped(Bounds area, Bounds other, double period) {
    const auto shift = std::round((area.center().x - other.center().x) / period) * period;
    return area.intersects({other.west + shift, other.south, other.east + shift, other.north});
}

bool navigationVector(std::string_view id) {
    // NOAA IDs are unqualified. A local file with the same name has a prefix.
    return id.find(':') == id.npos || isCommunityChart(id) || isLegacyChart(id);
}

unsigned idleMeshJobs(unsigned workers, std::chrono::steady_clock::duration quiet) {
    using namespace std::chrono_literals;
    // Keep the pool's visible lane free. A single worker is interruptible.
    if (quiet < 1s) return 0;
    const unsigned target = quiet < 3s ? 1 : quiet < 6s ? 2 : 4;
    return std::min(target, workers > 1 ? workers - 1 : 1);
}

bool canWarmOsea(const OseaSlice& slice, std::size_t budget) {
    // The streaming decoder reserves one frame. An optional whole-cell
    // build stages a feature index and a mesh as well. Estimate 1 KiB per
    // record plus the loader's 6x geometry allowance for the entire slice,
    // including shared bands. Never apply this estimate to visible loads.
    const auto geometry = 6ULL * slice.length;
    return geometry <= budget && slice.featureCount <= (budget - geometry) / 1024;
}

bool canQueueChart(std::span<const Chart> pending, const Chart& chart) {
    // Neighbours selected for the range of their lights often return no
    // geometry. Deliver their coverage too, without blocking the centre page.
    const auto empty = [](const Chart& item) {
        return item.tiles.empty() && !item.rasterPage && isCommunityChart(item.id());
    };
    const auto light = static_cast<std::size_t>(std::ranges::count_if(pending, empty));
    return empty(chart) ? light < 8 : pending.size() - light < 2;
}

bool usesOseaPreview(const ChartSources& sources, const std::string& id) {
    if (!sources.providerCatalogue) return false;
    const auto cell = sources.providerCatalogue->find(id);
    return cell != sources.providerCatalogue->end() && cell->second.usage >= 4;
}

void dropOptionalCoverage(DesiredCharts& desired, const ResidentCharts& residents,
                          const ProviderCatalogue* catalogue, unsigned usageBand) {
    if (!catalogue) return;
    const auto broader = [&](const std::string& id) {
        const auto cell = catalogue->find(id);
        return cell != catalogue->end() && cell->second.osea && cell->second.usage < oseaViewportBand(usageBand) &&
            std::ranges::find(desired.pinned, id) == desired.pinned.end();
    };
    std::erase_if(desired.unavailable, broader);
    std::erase_if(desired.charts, [&](const std::string& id) { return broader(id) && !residents.contains(id); });
}

std::vector<NoaaViewport> vectorZoomViews(const NoaaViewport& view, int direction) {
    std::vector<NoaaViewport> result;
    if (!view.view || !view.logicalSize || view.view->tilt != 0) return result;
    // Look across at most one band boundary in either direction. Use the
    // same hysteresis and quilt as the next real camera request.
    const auto predict = [&](int sign) {
        for (int steps : {1, 2}) {
            auto camera = *view.view;
            camera.metersPerPixel *= std::exp2(-0.5 * sign * steps);
            const auto band = chartBandForViewScale(displayedScale(camera), view.maxUsageBand);
            if (band == view.maxUsageBand) continue;
            auto next = noaaViewport(camera, *view.logicalSize);
            next.maxUsageBand = band;
            next.quilt = view.quilt;
            result.push_back(std::move(next));
            break;
        }
    };
    predict(direction < 0 ? -1 : 1);
    predict(direction < 0 ? 1 : -1);
    return result;
}

bool needsOseaRefinement(const Chart& chart) {
    if (!chart.meshPage || !chart.meshPage->previewScale) return false;
    // A distant cell can be selected solely for the range of its lights.
    // If none reach this page, keep the verified pack and empty query result.
    // Its region and scale still invalidate it on a later pan or zoom.
    return !chart.tiles.empty() || overlapsWrapped(chart.meshPage->region, chart.bounds, worldWidth);
}

bool covers(const ResidentChart& chart, const NoaaViewport& view) {
    if (!view.meshViewport) return true;
    const auto& request = *view.meshViewport;
    if (chart.page && chart.page->previewScale &&
        displayedScale({request.required.center(), request.metresPerPixel}) < chart.page->previewScale) return false;
    const auto required = chart.raster ? request.rasterRequired.value_or(request.required) : request.required;
    return chartMeshCovers(chart.bounds, chart.page, required) &&
        (!chart.raster || sameRasterScale(chart.rasterRequestScale, request.metresPerPixel, chart.rasterSamplingFloor));
}

bool ResidencyView::current(const std::string& cell, const NoaaViewport& view) const {
    const auto found = residentCharts.find(cell);
    return found != residentCharts.end() && !found->second.awaitingRefinement &&
        (found->second.raster || found->second.portrayalRevision == revision) &&
        covers(found->second, view);
}

bool ResidencyView::pinnedOnScreen(const std::string& cell, const NoaaViewport& view) const {
    const auto found = residentCharts.find(cell);
    return found != residentCharts.end() && (!view.meshViewport ||
        overlapsWrapped(view.meshViewport->required, found->second.bounds, worldWidth));
}

bool ResidencyView::anyOnScreen(const NoaaViewport& view) const {
    return std::ranges::any_of(residentCharts, [&](const auto& item) {
        return !view.meshViewport || overlapsWrapped(view.meshViewport->required, item.second.bounds, worldWidth);
    });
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
        // Rotation and tilt change the geographic footprint without zooming.
        const auto scale = viewport.view ? viewport.view->metersPerPixel : span;
        const auto oldScale = previousView->view ? previousView->view->metersPerPixel : previousSpan;
        motion.zoom = scale < oldScale * 0.97 ? 1 : scale > oldScale * 1.03 ? -1 : 0;
    }
    return motion;
}

static double viewportDistance(const ProviderCell& cell, const ViewFootprint& footprint, const View& view) {
    double distance = std::numeric_limits<double>::infinity();
    for (const auto& box : cell.coverage) {
        const auto sw = mercator(box.west, box.south);
        const auto ne = mercator(box.east, box.north);
        const Bounds panel{sw.x, sw.y, ne.x, ne.y};
        if (std::ranges::any_of(footprint.shifts(panel), [&](double shift) {
            return footprint.intersects(panel, shift);
        })) distance = std::min(distance, screenDistance(view, panel));
    }
    return distance;
}

std::vector<std::string> inlandViewportDownloads(const ChartSources& sources, const ChartViewport& viewport,
                                                 std::span<const std::string> visible, const RetryTimes& retryAfter) {
    if (sources.offline || !sources.prefetchNm || !sources.providerCatalogue || !viewport.view ||
        !viewport.logicalSize || usesWorldOverview(*viewport.view, *viewport.logicalSize)) return {};
    // The merged catalogue retains previously visited regions and disabled
    // layers. Apply the current discovery bounds again, including on zoom out.
    const auto regional = chartProvidersForView(sources.providers, viewport);
    if (std::ranges::none_of(regional, isInlandProvider)) return {};

    const ViewFootprint footprint(*viewport.view, *viewport.logicalSize);
    const auto& catalogue = *sources.providerCatalogue;
    using Package = std::pair<ChartProvider, std::string_view>;
    std::set<Package> seen;
    for (const auto& id : visible) {
        const auto it = catalogue.find(id);
        if (it != catalogue.end()) seen.emplace(it->second.provider, it->second.archiveId());
    }
    std::vector<std::pair<double, std::string_view>> ranked;
    for (const auto& [id, cell] : catalogue) {
        if (!isInlandProvider(cell.provider) || std::ranges::find(regional, cell.provider) == regional.end() ||
            cell.downloadUrl().empty() || retryAfter.contains(id) ||
            (viewport.quilt && viewport.quilt->hidden.contains(id))) continue;
        const auto distance = viewportDistance(cell, footprint, *viewport.view);
        if (std::isfinite(distance)) ranked.emplace_back(distance, id);
    }
    std::ranges::sort(ranked);
    // The nearest eligible cell represents the entire ZIP. ELWIS can
    // supply dozens of members from a single waterway download.
    std::vector<std::string> result;
    for (const auto& [distance, id] : ranked) {
        const auto& cell = catalogue.at(std::string(id));
        if (!seen.emplace(cell.provider, cell.archiveId()).second) continue;
        std::error_code ignored;
        if (!std::filesystem::is_regular_file(providerPackagePath(sources.cacheDirectory, cell), ignored))
            result.emplace_back(id);
    }
    return result;
}

std::vector<std::string> peruViewportDownloads(const ChartSources& sources, const ChartViewport& viewport,
                                               std::span<const std::string> visible, const RetryTimes& retryAfter) {
    if (sources.offline || !sources.prefetchNm || !sources.providerCatalogue ||
        !sources.selectedProviders().contains(ChartProvider::peru) || !viewport.view || !viewport.logicalSize ||
        usesWorldOverview(*viewport.view, *viewport.logicalSize)) return {};

    // A port plan can cover the entire screen. Cache intersecting sheets
    // beneath it for zooming out, regardless of the nearby radius.
    const ViewFootprint footprint(*viewport.view, *viewport.logicalSize);
    std::vector<std::tuple<int, double, std::string>> ranked;
    // Bound the lookup even when the shared catalogue includes all of Europe.
    for (const auto& sheet : peruRasterSheets()) {
        auto id = sheet.id();
        if (retryAfter.contains(id) || (viewport.quilt && viewport.quilt->hidden.contains(id)) ||
            std::ranges::find(visible, id) != visible.end()) continue;
        const auto found = sources.providerCatalogue->find(id);
        if (found == sources.providerCatalogue->end() || found->second.downloadUrl().empty()) continue;
        const auto& cell = found->second;
        const double distance = viewportDistance(cell, footprint, *viewport.view);
        if (!std::isfinite(distance)) continue;
        std::error_code ignored;
        if (std::filesystem::is_regular_file(providerPackagePath(sources.cacheDirectory, cell), ignored)) continue;
        ranked.emplace_back(-static_cast<int>(cell.compilationScale), distance, std::move(id));
    }
    std::ranges::sort(ranked);
    std::vector<std::string> result;
    for (auto& [scale, distance, id] : ranked) result.push_back(std::move(id));
    return result;
}

std::optional<ChartPageRequest> neighborRasterPage(const ChartViewport& viewport, ChartMotion motion,
                                                    const ProviderCell& cell) {
    if (!viewport.meshViewport || !isRasterProvider(cell.provider)) return {};
    const auto& page = *viewport.meshViewport;
    const auto view = page.rasterRequired.value_or(page.required);
    if (!view.valid() || !(page.metresPerPixel > 0)) return {};
    const double pixel = page.metresPerPixel * std::exp2(-0.25 * motion.zoom);
    const double halfWidth = (view.east - view.west) * 0.5;
    const double halfHeight = (view.north - view.south) * 0.5;
    Point focus = view.center();
    // For a pan prepare just across the leading edge. For a wheel step
    // start near the centre, where the user is most likely to zoom.
    const double norm = std::max(std::abs(motion.east), std::abs(motion.north));
    if (motion.zoom == 0 && norm > 0) {
        focus.x += (halfWidth + 96 * pixel) * motion.east / norm;
        focus.y += (halfHeight + 96 * pixel) * motion.north / norm;
    }
    Point nearest{};
    double best = std::numeric_limits<double>::infinity();
    for (const auto& box : cell.coverage) {
        const auto sw = mercator(box.west, box.south);
        const auto ne = mercator(box.east, box.north);
        const Point point{std::clamp(focus.x, sw.x, ne.x), std::clamp(focus.y, sw.y, ne.y)};
        const auto distance = std::hypot(point.x - focus.x, point.y - focus.y);
        if (distance < best) {
            best = distance;
            nearest = point;
        }
    }
    if (best > std::hypot(halfWidth, halfHeight)) return {};
    const auto d = 96 * pixel;
    const Bounds patch{nearest.x - d, nearest.y - d, nearest.x + d, nearest.y + d};
    return ChartPageRequest{patch, patch, pixel, patch};
}

std::vector<ChartPageRequest> rasterReadAhead(const NoaaViewport& viewport,
                                              const std::optional<NoaaViewport>& previous) {
    std::vector<ChartPageRequest> result;
    if (!viewport.meshViewport || !viewport.meshViewport->rasterRequired) return result;
    const auto& page = *viewport.meshViewport;
    const auto box = *page.rasterRequired;
    const double width = box.east - box.west;
    const double height = box.north - box.south;
    if (!(width > 0 && width < worldWidth && height > 0 && page.metresPerPixel > 0)) return result;
    const auto add = [&](Bounds region, double scale) {
        result.push_back({region, region, scale, region});
    };
    const auto* prior = previous && previous->meshViewport && previous->meshViewport->rasterRequired
        ? &*previous->meshViewport : nullptr;
    const auto center = box.center();
    const auto start = prior ? prior->rasterRequired->center() : center;
    const auto dx = std::remainder(center.x - start.x, worldWidth);
    const auto dy = center.y - start.y;
    if (std::abs(dx) > width || std::abs(dy) > height) return result;
    const auto ratio = prior && prior->metresPerPixel > 0 ? page.metresPerPixel / prior->metresPerPixel : 1.0;
    if (ratio < 0.95 || ratio > 1.05 || (std::abs(dx) < page.metresPerPixel && std::abs(dy) < page.metresPerPixel)) {
        // A wheel step about a fixed cursor moves the centre by the previous
        // displacement times the zoom factor. Bound the offset on a mixed gesture.
        const auto factor = std::exp2(ratio > 1.05 ? 0.25 : -0.25);
        const auto x = center.x + std::clamp(dx * factor, -width / 2, width / 2);
        const auto y = center.y + std::clamp(dy * factor, -height / 2, height / 2);
        add({x - factor * width / 2, y - factor * height / 2,
             x + factor * width / 2, y + factor * height / 2}, page.metresPerPixel * factor);
        return result;
    }
    // Decode only the next exposed strips. The grid includes the unused
    // remainder of each boundary tile. Allow a second tile on faster drags.
    const auto ahead = [&](double distance) {
        return std::clamp(std::abs(distance) * 4, 256 * page.metresPerPixel, 512 * page.metresPerPixel);
    };
    if (std::abs(dx) >= page.metresPerPixel) {
        const auto edge = dx > 0 ? box.east : box.west;
        add({dx > 0 ? edge : edge - ahead(dx), box.south,
             dx > 0 ? edge + ahead(dx) : edge, box.north}, page.metresPerPixel);
    }
    if (std::abs(dy) >= page.metresPerPixel) {
        const auto edge = dy > 0 ? box.north : box.south;
        add({box.west, dy > 0 ? edge : edge - ahead(dy),
             box.east, dy > 0 ? edge + ahead(dy) : edge}, page.metresPerPixel);
    }
    return result;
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
