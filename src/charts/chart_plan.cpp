/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "charts/chart_plan.hpp"
#include "enc/s101_updates.hpp"
#include "core/coordinates.hpp"
#include "core/raster_sampling.hpp"
#include "downloader/chart_provider.hpp"

#include <geos_c.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace chart {
namespace {

constexpr double edgeTolerance = 1e-9;
constexpr std::size_t maxGapPieces = 4096;

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart selection canceled");
}

Bounds intersection(Bounds first, Bounds second) {
    return {std::max(first.west, second.west), std::max(first.south, second.south),
            std::min(first.east, second.east), std::min(first.north, second.north)};
}

bool hasArea(Bounds bounds) {
    return bounds.east - bounds.west > edgeTolerance && bounds.north - bounds.south > edgeTolerance;
}

// Area of the union of the footprints within a region, exact for any number
// of footprints: a sweep across their west and east edges.
double coveredArea(Bounds region, std::span<const Bounds> footprints) {
    std::vector<Bounds> shared;
    std::vector<double> edges;
    for (const auto footprint : footprints) {
        const auto part = intersection(region, footprint);
        if (!hasArea(part)) continue;
        shared.push_back(part);
        edges.push_back(part.west);
        edges.push_back(part.east);
    }
    std::ranges::sort(edges);
    edges.erase(std::ranges::unique(edges).begin(), edges.end());
    double total = 0;
    std::vector<std::pair<double, double>> spans;
    for (std::size_t edge = 1; edge < edges.size(); ++edge) {
        const double west = edges[edge - 1];
        const double east = edges[edge];
        spans.clear();
        for (const auto part : shared) {
            if (part.west <= west && part.east >= east) spans.emplace_back(part.south, part.north);
        }
        std::ranges::sort(spans);
        double covered = 0;
        double top = -std::numeric_limits<double>::infinity();
        for (const auto& [south, north] : spans) {
            covered += std::max(0.0, north - std::max(south, top));
            top = std::max(top, north);
        }
        total += covered * (east - west);
    }
    return total;
}

// Parts of the view no selected chart's rectangle covers yet.
class Gaps {
public:
    explicit Gaps(Bounds view) {
        if (hasArea(view)) pieces_.push_back(view);
    }

    [[nodiscard]] bool empty() const { return pieces_.empty(); }

    // Gap area the footprints cover, counting overlapping footprints once.
    // -1 when they cover no gap at all.
    [[nodiscard]] double overlap(std::span<const Bounds> footprints) const {
        double total = 0;
        bool any = false;
        for (const auto gap : pieces_) {
            if (std::ranges::none_of(footprints, [&](Bounds footprint) {
                return hasArea(intersection(gap, footprint));
            })) continue;
            any = true;
            total += coveredArea(gap, footprints);
        }
        return any ? total : -1.0;
    }

    void subtract(std::span<const Bounds> footprints) {
        for (const auto coverage : footprints) {
            std::vector<Bounds> pieces;
            std::erase_if(pieces_, [&](Bounds gap) {
                const auto overlap = intersection(gap, coverage);
                if (!hasArea(overlap)) return false;
                for (const auto piece : {Bounds{gap.west, gap.south, overlap.west, gap.north},
                                         Bounds{overlap.east, gap.south, gap.east, gap.north},
                                         Bounds{overlap.west, gap.south, overlap.east, overlap.south},
                                         Bounds{overlap.west, overlap.north, overlap.east, gap.north}}) {
                    if (hasArea(piece)) pieces.push_back(piece);
                }
                return true;
            });
            pieces_.insert(pieces_.end(), pieces.begin(), pieces.end());
            if (pieces_.size() > maxGapPieces) {
                // Too fragmented to track: keep one rectangle around every gap.
                // That can select more charts, never fewer.
                Bounds merged;
                for (const auto piece : pieces_) merged.merge(piece);
                pieces_ = {merged};
            }
        }
    }

private:
    std::vector<Bounds> pieces_;
};

class PolygonGaps {
public:
    struct Deleter {
        GEOSContextHandle_t context;
        void operator()(GEOSGeometry* value) const { if (value) GEOSGeom_destroy_r(context, value); }
    };
    using Geometry = std::unique_ptr<GEOSGeometry, Deleter>;

    explicit PolygonGaps(const CoverageRequest& request)
        : context_(GEOS_init_r(), GEOS_finish_r), view_(request.view),
          viewport_(request.viewportPolygon
              ? translated(decode(*request.viewportPolygon).get(), longitudeShift(request.viewportPolygon->envelope))
              : rectangle(view_)),
          gaps_(handle(GEOSGeom_clone_r(context_.get(), viewport_.get()))) {}

    [[nodiscard]] bool empty() const { return empty_; }

    Geometry footprint(const CoverageCandidate& candidate) const {
        auto covered = handle();
        auto excluded = handle();
        if (candidate.polygons.empty()) {
            for (const auto bounds : candidate.footprints) {
                merge(covered, handle(GEOSIntersection_r(context_.get(), rectangle(bounds).get(), viewport_.get())));
            }
        } else {
            for (const auto& polygon : candidate.polygons) {
                auto shape = decode(polygon);
                const auto closest = longitudeShift(polygon.envelope);
                for (const auto shift : {closest, closest - 360.0, closest + 360.0}) {
                    auto box = polygon.envelope;
                    box.west += shift;
                    box.east += shift;
                    if (!hasArea(intersection(box, view_))) continue;
                    auto positioned = translated(shape.get(), shift);
                    merge(polygon.exclusion ? excluded : covered,
                          handle(GEOSIntersection_r(context_.get(), positioned.get(), viewport_.get())));
                }
            }
        }
        if (covered && excluded) {
            covered = handle(GEOSDifference_r(context_.get(), covered.get(), excluded.get()));
        }
        if (covered && !candidate.packRegions.empty()) {
            auto mask = handle();
            for (const auto& region : candidate.packRegions) {
                auto [it, fresh] = regions_.try_emplace(region.get(), handle());
                if (fresh) {
                    auto* reader = GEOSGeoJSONReader_create_r(context_.get());
                    if (!reader) throw std::runtime_error("Cannot initialize pack coverage reader");
                    auto shape = handle(GEOSGeoJSONReader_readGeometry_r(context_.get(), reader, region->c_str()));
                    GEOSGeoJSONReader_destroy_r(context_.get(), reader);
                    if (!shape) throw std::runtime_error("Invalid chart pack coverage");
                    // Masks are split at the date line. Include the adjacent copy
                    // when a viewport wraps through 180 degrees.
                    for (const auto shift : {0., -360., 360.}) {
                        if (shift + 180 <= view_.west || shift - 180 >= view_.east) continue;
                        const auto copy = translated(shape.get(), shift);
                        merge(it->second, handle(GEOSIntersection_r(context_.get(), copy.get(), viewport_.get())));
                    }
                }
                if (it->second) merge(mask, translated(it->second.get(), 0));
            }
            if (!mask) return handle();
            covered = handle(GEOSIntersection_r(context_.get(), covered.get(), mask.get()));
        }
        if (!covered || area(covered.get()) <= edgeTolerance) return handle();
        return covered;
    }

    bool covers(const GEOSGeometry* shape, Point center) const {
        const auto point = handle(GEOSGeom_createPointFromXY_r(context_.get(), center.x, center.y));
        return point && GEOSCovers_r(context_.get(), shape, point.get()) == 1;
    }

    // Bound the cost of a transient geographic preview on the render thread.
    // Complex cells retain their envelope and exact membership test.
    std::vector<std::uint8_t> preview(const GEOSGeometry* shape) const {
        if (GEOSGetNumCoordinates_r(context_.get(), shape) > 1024) return {};
        std::size_t size{};
        auto* bytes = GEOSGeomToWKB_buf_r(context_.get(), shape, &size);
        if (!bytes) return {};
        const auto release = [&](unsigned char* data) { GEOSFree_r(context_.get(), data); };
        const std::unique_ptr<unsigned char, decltype(release)> buffer(bytes, release);
        return {bytes, bytes + size};
    }

    double overlap(const GEOSGeometry* shape) const {
        const auto shared = handle(GEOSIntersection_r(context_.get(), gaps_.get(), shape));
        const auto value = area(shared.get());
        return value > edgeTolerance ? value : -1;
    }

    void subtract(const GEOSGeometry* shape) {
        gaps_ = handle(GEOSDifference_r(context_.get(), gaps_.get(), shape));
        if (!gaps_) throw std::runtime_error("Cannot subtract exact chart coverage");
        empty_ = GEOSisEmpty_r(context_.get(), gaps_.get()) == 1;
    }

private:
    using Context = std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)>;

    Geometry handle(GEOSGeometry* value = nullptr) const { return Geometry(value, Deleter{context_.get()}); }

    Geometry rectangle(Bounds bounds) const {
        if (!context_) throw std::runtime_error("Cannot initialize chart coverage geometry");
        return handle(GEOSGeom_createRectangle_r(context_.get(), bounds.west, bounds.south, bounds.east, bounds.north));
    }

    Geometry decode(const CoveragePolygon& polygon) const {
        auto shape = handle(GEOSGeomFromWKB_buf_r(context_.get(), polygon.wkb.data(), polygon.wkb.size()));
        if (shape && GEOSisValid_r(context_.get(), shape.get()) != 1) {
            shape = handle(GEOSMakeValid_r(context_.get(), shape.get()));
        }
        if (!shape) throw std::runtime_error("Cannot decode exact chart coverage");
        return shape;
    }

    Geometry translated(const GEOSGeometry* shape, double shift) const {
        return shift ? handle(GEOSGeom_transformXY_r(context_.get(), shape,
            [](double* x, double*, void* value) {
                *x += *static_cast<const double*>(value);
                return 1;
            }, &shift)) : handle(GEOSGeom_clone_r(context_.get(), shape));
    }

    void merge(Geometry& total, Geometry part) const {
        if (!part) throw std::runtime_error("Cannot intersect exact chart coverage");
        if (total) {
            total = handle(GEOSUnion_r(context_.get(), total.get(), part.get()));
            if (!total) throw std::runtime_error("Cannot combine exact chart coverage");
        } else {
            total = std::move(part);
        }
    }

    double longitudeShift(Bounds bounds) const {
        return std::round((view_.center().x - bounds.center().x) / 360.0) * 360.0;
    }

    double area(const GEOSGeometry* shape) const {
        double result{};
        if (!shape || !GEOSArea_r(context_.get(), shape, &result)) {
            throw std::runtime_error("Cannot measure exact chart coverage");
        }
        return result;
    }

    Context context_;
    mutable std::map<const std::string*, Geometry> regions_;
    Bounds view_;
    Geometry viewport_;
    Geometry gaps_;
    bool empty_{};
};

// Peru's sparse portfolio has no national sheet. Even a tiny harbour
// or river panel may be the only chart of that location.
bool isPeruSheet(std::string_view id) {
    return id.starts_with("peru:");
}

// Use the same preference for claiming coverage and painting it. Keep
// Peru's insets above the coast and river at overview scales. Elsewhere
// prefer sheets down to one fifth of their printed size.
bool preferRaster(std::string_view id, std::uint32_t compilationScale, double displayScale) {
    return isPeruSheet(id) || compilationScale * 5.0 >= displayScale;
}

ChartRole roleFor(const Chart& chart, const DesiredCharts& desired) {
    if (std::ranges::find(desired.pinned, chart.id()) != desired.pinned.end()) return ChartRole::preferred;
    if (chart.rasterPage && desired.camera) {
        const double scale = desired.rasterSelectionScale > 0 ? desired.rasterSelectionScale : displayedScale(*desired.camera);
        return preferRaster(chart.id(), chart.compilationScale, scale)
            ? ChartRole::preferred : ChartRole::fill;
    }
    const unsigned target = desired.targetBand;
    if (target == 0 || chart.usageBand == 0 || chart.usageBand <= target) return ChartRole::preferred;
    return ChartRole::fill;
}

// Bottom first: fallbacks, then finer fill charts with the coarsest on top,
// then preferred charts with the finest on top. Every chart has a distinct key
// unless it is the same source, so arrival order never decides the result.
bool paintsBelow(const ActiveChart& left, const ActiveChart& right) {
    const auto& a = *left.chart;
    const auto& b = *right.chart;
    if (isCommunityChart(a.id()) != isCommunityChart(b.id())) return isCommunityChart(a.id());
    if (left.role != right.role) return left.role < right.role;
    const auto source = [](const Chart& chart) {
        return std::tuple{std::string_view(chart.name), std::basic_string_view<std::filesystem::path::value_type>(chart.encSource.path.native()),
                          chart.encSource.archiveIndex.value_or(std::numeric_limits<std::size_t>::max()),
                          std::string_view(chart.encSource.fingerprint)};
    };
    if (a.usageBand == b.usageBand && isLegacyChart(a.id()) != isLegacyChart(b.id())) return isLegacyChart(a.id());
    if (a.usageBand != b.usageBand || a.compilationScale != b.compilationScale) {
        if (left.role == ChartRole::fill) {
            return std::pair{b.usageBand, a.compilationScale} < std::pair{a.usageBand, b.compilationScale};
        }
        return std::pair{a.usageBand, b.compilationScale} < std::pair{b.usageBand, a.compilationScale};
    }
    return source(a) < source(b);
}

Bounds mercatorArea(const NoaaArea& area) {
    const auto lower = mercator(area.west, area.south);
    auto upper = mercator(area.east, area.north);
    if (upper.x < lower.x) upper.x += worldWidth;
    return {lower.x, lower.y, upper.x, upper.y};
}

bool overlapsArea(Bounds bounds, Bounds area) {
    if (!bounds.valid()) return false;
    const double nearest = std::round((area.center().x - bounds.center().x) / worldWidth);
    for (int copy = -1; copy <= 1; ++copy) {
        const double shift = (nearest + copy) * worldWidth;
        if (area.intersects({bounds.west + shift, bounds.south, bounds.east + shift, bounds.north})) {
            return true;
        }
    }
    return false;
}

double cross(Point origin, Point a, Point b) {
    return (a.x - origin.x) * (b.y - origin.y) - (a.y - origin.y) * (b.x - origin.x);
}

bool triangleContains(Point a, Point b, Point c, Point point) {
    const double first = cross(a, b, point);
    const double second = cross(b, c, point);
    const double third = cross(c, a, point);
    const bool negative = first < 0 || second < 0 || third < 0;
    const bool positive = first > 0 || second > 0 || third > 0;
    return !(negative && positive);
}

double dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}

} // namespace

bool rasterIdentity(std::string_view cell) {
    const auto separator = cell.find(':');
    if (separator == std::string_view::npos) return false;
    const auto provider = chartProviderById(cell.substr(0, separator));
    return provider && isRasterProvider(*provider);
}

namespace {

void showEdition(ChartStackEntry& key, const EditionChoice* edition) {
    if (!edition || edition->sharedCell.empty()) return;
    key.sharedCell = edition->sharedCell;
    key.s101 = edition->s101;
    key.replaced = edition->replaced;
}

} // namespace

std::vector<EditionChoice> chooseEditions(std::span<const CellEdition> charts, const ChartQuilt& quilt) {
    std::vector<EditionChoice> choices;
    if (std::ranges::none_of(charts, isS101FileName, &CellEdition::cell)) return choices;
    choices.resize(charts.size());
    const auto competes = [&](const CellEdition& chart) { return chart.usable && !quilt.hidden.contains(chart.id); };
    // The choice of the mariner, then the date, then the standard.
    const auto rank = [&](std::size_t index) {
        std::string date(charts[index].issueDate);
        std::erase(date, '-');
        return std::tuple(quilt.editions.contains(charts[index].id), std::move(date), choices[index].s101);
    };
    for (std::size_t index = 0; index < charts.size(); ++index) {
        choices[index].s101 = isS101FileName(charts[index].cell);
        if (!choices[index].s101) continue;
        const auto cell = s57CellName(charts[index].cell);
        for (std::size_t other = 0; other < charts.size(); ++other) {
            if (charts[other].cell != cell || !overlapsArea(charts[index].bounds, charts[other].bounds)) continue;
            choices[index].sharedCell = choices[other].sharedCell = cell;
            if (competes(charts[index]) && competes(charts[other])) {
                choices[rank(index) < rank(other) ? index : other].replaced = true;
            }
        }
    }
    return choices;
}

CoverageSelection selectCoverage(const CoverageRequest& request, std::span<const CoverageCandidate> candidates,
                                 std::stop_token stop) {
    CoverageSelection result;
    const CoverageCandidate* reference = nullptr;
    std::vector<const CoverageCandidate*> ordered;
    std::optional<PolygonGaps> exact;
    if (request.viewportPolygon || std::ranges::any_of(candidates, [](const auto& candidate) {
        return !candidate.polygons.empty() || !candidate.packRegions.empty();
    })) {
        exact.emplace(request);
    }
    std::map<const CoverageCandidate*, PolygonGaps::Geometry> exactFootprints;
    const auto hidden = [&](const CoverageCandidate& candidate) {
        return request.quilt && request.quilt->hidden.contains(candidate.id);
    };
    ordered.reserve(candidates.size());
    std::vector<CellEdition> cells;
    if (std::ranges::any_of(candidates, isS101FileName, &CoverageCandidate::cell)) {
        for (const auto& candidate : candidates) {
            Bounds bounds;
            for (const auto box : candidate.footprints) bounds.merge(box);
            cells.push_back({candidate.id, candidate.cell, candidate.issueDate, bounds, candidate.usable});
        }
    }
    const auto editions = chooseEditions(cells, request.quilt ? *request.quilt : ChartQuilt{});
    for (const auto& candidate : candidates) {
        checkStop(stop);
        const auto* edition = editions.empty() ? nullptr : &editions[static_cast<std::size_t>(&candidate - candidates.data())];
        if (exact) {
            auto shape = exact->footprint(candidate);
            if (!shape) continue;
            exactFootprints.emplace(&candidate, std::move(shape));
        } else if (candidate.footprints.empty()) {
            continue;
        }
        // Build the piano before the gap pass can discard a covered sheet.
        // Test the same clipped geometry, including CATCOV exclusions and holes.
        if (request.quilt && request.center && !candidate.symbolReachOnly &&
            (candidate.usable || candidate.id == request.quilt->reference)) {
            const auto center = *request.center;
            const auto box = std::ranges::find_if(candidate.footprints, [&](Bounds area) {
                return area.contains({center.x, center.y, center.x, center.y});
            });
            if (box != candidate.footprints.end() &&
                (!exact || exact->covers(exactFootprints.at(&candidate).get(), center))) {
                ChartStackEntry key{candidate.id, candidate.compilationScale, candidate.band, *box};
                key.name = candidate.name;
                key.available = candidate.usable;
                showEdition(key, edition);
                if (!candidate.polygons.empty() || !candidate.packRegions.empty())
                    key.polygon = exact->preview(exactFootprints.at(&candidate).get());
                result.stack.push_back(std::move(key));
                if (candidate.usable && candidate.id == request.quilt->reference &&
                    !request.quilt->hidden.contains(candidate.id)) {
                    reference = &candidate;
                }
            }
        }
        // Hiding a community chart leaves its place empty. A broader one must
        // not take over, so keep the hidden footprint until coverage is claimed.
        if (hidden(candidate) && (!isCommunityChart(candidate.id) || candidate.symbolReachOnly)) continue;
        if (!candidate.pianoOnly && !(edition && edition->replaced)) ordered.push_back(&candidate);
    }
    const bool raster = request.rasterDisplayScale > 0;
    std::ranges::sort(ordered, {}, [&](const CoverageCandidate* candidate) {
        const auto scale = candidate->compilationScale;
        const bool fill = raster && !preferRaster(candidate->id, scale, request.rasterDisplayScale);
        unsigned rank = candidate->band;
        if (raster) rank = fill ? std::numeric_limits<unsigned>::max() - scale : scale;
        // Community charts only fill gaps, so the finest one claims a place first.
        const bool community = isCommunityChart(candidate->id);
        if (community) rank = std::numeric_limits<unsigned>::max() - rank;
        // Within a band official charts go before old commercial data.
        return std::tuple{community, fill, rank, isLegacyChart(candidate->id), candidate->distance,
                          std::string_view(candidate->id)};
    });

    unsigned coarsest = std::numeric_limits<unsigned>::max();
    for (const auto* candidate : ordered) {
        if (candidate->usable && !isCommunityChart(candidate->id)) coarsest = std::min(coarsest, candidate->band);
    }
    result.targetBand = coarsest == std::numeric_limits<unsigned>::max()
        ? request.displayBand : std::max(request.displayBand, coarsest);

    Gaps gaps(request.view);
    const auto hasGaps = [&] { return !(exact ? exact->empty() : gaps.empty()); };
    const auto fillsGap = [&](const CoverageCandidate& candidate) {
        const auto overlap = exact ? exact->overlap(exactFootprints.at(&candidate).get()) : gaps.overlap(candidate.footprints);
        return overlap >= 0 && (overlap >= request.minimumGapArea || (raster && isPeruSheet(candidate.id)));
    };
    const auto claim = [&](const CoverageCandidate& candidate) {
        if (exact) exact->subtract(exactFootprints.at(&candidate).get());
        else gaps.subtract(candidate.footprints);
    };
    // Reserve a slot and claim coverage first, even for a normally eclipsed
    // raster sheet, finer band or community cell. Preserve automatic gap fill.
    if (reference) {
        result.charts.push_back(reference->id);
        claim(*reference);
        std::erase(ordered, reference);
    }
    // Keep every preferred vector band. For raster charts start with the
    // finest readable sheet and add others only for remaining coverage,
    // so a harbour plan need not load the entire ocean chart stack.
    for (const auto* candidate : ordered) {
        checkStop(stop);
        const bool preferred = !raster && candidate->band <= result.targetBand;
        if (!preferred && !hasGaps()) break;
        if (!candidate->usable || isCommunityChart(candidate->id)) continue;
        if (preferred || fillsGap(*candidate)) {
            result.charts.push_back(candidate->id);
            if (hasGaps()) claim(*candidate);
        }
    }
    // Symbol reach may overlap a gap but never supplies surface coverage.
    // Queue these behind the actual cells without consuming any gaps.
    std::vector<const CoverageCandidate*> symbols;
    if (hasGaps()) {
        for (const auto* candidate : ordered) {
            if (candidate->usable && candidate->symbolReachOnly && fillsGap(*candidate)) symbols.push_back(candidate);
        }
    }
    // Only fill gaps after every usable official band has had a chance.
    // The community compilation scale is for symbol sizing, not priority.
    for (const auto* candidate : ordered) {
        checkStop(stop);
        if (!hasGaps()) break;
        if (candidate->symbolReachOnly || !isCommunityChart(candidate->id)) continue;
        if (hidden(*candidate)) {
            claim(*candidate);
        } else if (candidate->usable && fillsGap(*candidate)) {
            result.charts.push_back(candidate->id);
            claim(*candidate);
        }
    }
    for (const auto* candidate : symbols) result.charts.push_back(candidate->id);
    // What is left uncovered and could have been covered.
    for (const auto* candidate : ordered) {
        checkStop(stop);
        if (!hasGaps()) break;
        if (!candidate->usable && !candidate->symbolReachOnly && fillsGap(*candidate)) {
            result.unavailable.push_back(candidate->id);
            claim(*candidate);
        }
    }
    if (result.charts.size() > request.maxCharts) {
        // Keep the highest-priority coverage in selection order.
        result.charts.resize(request.maxCharts);
        result.truncated = true;
    }
    return result;
}

DesiredCharts desiredCharts(std::uint64_t generation, const NoaaViewport& viewport,
                            const NoaaViewSelection& selection, std::span<const std::string> pinned) {
    DesiredCharts desired{generation, selection.targetBand, viewport.area, selection.visible,
                          {}, selection.unavailable, selection.truncated,
                          viewport.meshViewport ? std::optional{viewport.meshViewport->required} : std::nullopt,
                          viewport.meshViewport ? viewport.meshViewport->rasterRequired : std::nullopt,
                          viewport.view, {}, viewport.meshViewport ? viewport.meshViewport->metresPerPixel : 0,
                          viewport.rasterSelectionScale, selection.preview};
    desired.quilt = viewport.quilt;
    std::ranges::copy_if(selection.visible, std::back_inserter(desired.rasterCells), rasterIdentity);
    for (const auto& cell : pinned) {
        if (std::ranges::find(desired.charts, cell) == desired.charts.end()) desired.charts.push_back(cell);
        desired.pinned.push_back(cell);
    }
    return desired;
}

std::vector<const Chart*> ActivePlan::drawOrder() const {
    std::vector<const Chart*> order;
    order.reserve(charts.size());
    for (const auto& entry : charts) order.push_back(entry.chart);
    return order;
}

void ChartActivation::addResident(const Chart& chart) {
    if (std::ranges::find(residents_, &chart) == residents_.end()) residents_.push_back(&chart);
    failures_.erase(chart.id());
    resourceLimits_.erase(chart.id());
}

void ChartActivation::removeResident(const Chart& chart) {
    // The caller destroys the chart next, before any update(): no stored list may keep it.
    std::erase(residents_, &chart);
    std::erase(previous_, &chart);
    std::erase_if(plan_.charts, [&](const ActiveChart& entry) { return entry.chart == &chart; });
}

bool ChartActivation::setDesired(DesiredCharts desired) {
    if (desired_ && desired.generation <= desired_->generation) return false;
    previous_ = plan_.drawOrder();
    const auto stale = [&](const auto& entry) { return entry.second < desired.generation; };
    std::erase_if(failures_, stale);
    std::erase_if(resourceLimits_, stale);
    desired_ = std::move(desired);
    return true;
}

void ChartActivation::markFailed(const std::string& cell, std::uint64_t generation) {
    if (desired_ && generation < desired_->generation) return;
    auto& stamp = failures_[cell];
    stamp = std::max(stamp, generation);
}

void ChartActivation::markResourceLimited(const std::string& cell, std::uint64_t generation) {
    if (desired_ && generation < desired_->generation) return;
    auto& stamp = resourceLimits_[cell];
    stamp = std::max(stamp, generation);
}

static std::vector<CellEdition> cellEditions(std::span<const Chart* const> charts) {
    std::vector<CellEdition> editions;
    editions.reserve(charts.size());
    for (const auto* chart : charts) editions.push_back({chart->id(), chart->name, chart->issueDate, chart->bounds});
    return editions;
}

bool ChartActivation::update(ChartProviderSelection providers, const ChartQuilt& quilt) {
    const auto enabled = [&](const std::string& id) {
        return providers.includesCell(id) && !quilt.hidden.contains(id);
    };
    ActivePlan next;
    if (!desired_) {
        for (const auto* chart : residents_) {
            if (!enabled(chart->id())) continue;
            if (chart->rasterPage || chart->portrayalRevision == portrayalRevision_) {
                next.charts.push_back({chart, ChartRole::preferred});
            }
        }
    } else {
        const auto& desired = *desired_;
        next.generation = desired.generation;
        next.targetBand = desired.targetBand;
        next.truncated = desired.truncated;
        std::ranges::copy_if(desired.unavailable, std::back_inserter(next.missing),
                             [&](const auto& id) { return enabled(id); });
        bool rasterIncomplete = std::ranges::any_of(next.missing, rasterIdentity);
        std::unordered_set<std::string_view> wanted;
        for (const auto& cell : desired.charts) {
            if (!enabled(cell) || !wanted.insert(cell).second) continue;
            bool found = false;
            bool staleRasterPage = false;
            bool raster = std::ranges::find(desired.rasterCells, cell) != desired.rasterCells.end();
            const Chart* partialPage = nullptr;
            for (const auto* chart : residents_) {
                if (chart->id() != cell || (!chart->rasterPage && chart->portrayalRevision != portrayalRevision_)) {
                    continue;
                }
                const auto& required = chart->rasterPage && desired.rasterViewport
                    ? desired.rasterViewport : desired.meshViewport;
                if (chart->rasterPage && required && overlapsArea(chart->bounds, *required)) {
                    raster = true;
                    staleRasterPage = desired.rasterMetresPerPixel > 0 &&
                        !sameRasterScale(chart->rasterPage->requestedMetresPerPixel, desired.rasterMetresPerPixel,
                                         chart->rasterPage->minimumProjectedMetresPerPixel);
                }
                if (required && !chartMeshCovers(chart->bounds, chart->meshPage, *required)) {
                    if ((chart->rasterPage ? chart->rasterPage->hasPixels() : !chart->tiles.empty()) && chart->meshPage &&
                        overlapsArea(chart->meshPage->region, *required)) {
                        partialPage = chart;
                    }
                    continue;
                }
                next.charts.push_back({chart, roleFor(*chart, desired)});
                found = true;
            }
            const auto limited = resourceLimits_.find(cell);
            const bool resourceLimited = limited != resourceLimits_.end() && limited->second >= desired.generation;
            // The loader can retire a pinned raster page to make room for its retry.
            raster |= resourceLimited && rasterIdentity(cell);
            if (found && !staleRasterPage) continue;
            const auto failed = failures_.find(cell);
            const bool loadFailed = failed != failures_.end() && failed->second >= desired.generation;
            // Keep an underlay even when a desired sheet is present at
            // the old sampling scale or cannot be admitted at this time.
            rasterIncomplete |= raster;
            if (found) continue;
            if (partialPage) {
                // Keep the available part in its paint tier while the next
                // page fills the part of the view just exposed.
                next.charts.push_back({partialPage, roleFor(*partialPage, desired)});
            }
            if (resourceLimited) {
                next.resourceLimited.push_back(cell);
                continue;
            }
            (loadFailed ? next.missing : next.pending).push_back(cell);
        }
        // A cold start may have no previous surface. Never let a preview
        // satisfy a detail request or obscure a chart from the selected band.
        const bool incomplete = !next.pending.empty() || !next.missing.empty() || !next.resourceLimited.empty();
        if (incomplete && !desired.preview.empty() && enabled(desired.preview)) {
            for (const auto* chart : residents_) {
                if (chart->id() == desired.preview && chart->portrayalRevision == portrayalRevision_ &&
                    (!desired.meshViewport || chartMeshCovers(chart->bounds, chart->meshPage, *desired.meshViewport))) {
                    next.charts.push_back({chart, ChartRole::fallback});
                    wanted.insert(desired.preview);
                    break;
                }
            }
        }
        // Keep what was shown beneath the new charts until they cover the view,
        // or while some coverage cannot be shown at all.
        if (rasterIncomplete || incomplete) {
            const Bounds view = desired.view ? mercatorArea(*desired.view) : Bounds{};
            for (const auto* chart : previous_) {
                // Only resident charts are alive: check that before reading one.
                if (std::ranges::find(residents_, chart) == residents_.end()) continue;
                if (!enabled(chart->id())) continue;
                if (!chart->rasterPage && chart->portrayalRevision != portrayalRevision_) continue;
                if (chart->rasterPage && chart->rasterPage->hasPixels()) {
                    if (desired.camera && !rasterIncomplete) continue;
                    const auto bounds = chart->meshPage ? chart->meshPage->region : chart->bounds;
                    const auto visible = desired.rasterViewport.value_or(desired.meshViewport.value_or(view));
                    // Keep only overlapping underlays. Each ready sheet
                    // paints immediately in its own tier, with its actual alpha.
                    if ((visible.valid() && !overlapsArea(bounds, visible)) ||
                        std::ranges::any_of(next.charts, [&](const auto& entry) {
                            return entry.chart->id() == chart->id();
                        })) continue;
                    next.charts.push_back({chart, ChartRole::fallback});
                    continue;
                }
                if (wanted.contains(chart->id()) || (view.valid() && !overlapsArea(chart->bounds, view))) continue;
                if (desired.meshViewport && chart->meshPage &&
                    !chartPageIntersects(*chart->meshPage, *desired.meshViewport)) {
                    continue;
                }
                next.charts.push_back({chart, ChartRole::fallback});
            }
        }
    }
    std::vector<const Chart*> drawn;
    for (const auto& entry : next.charts) drawn.push_back(entry.chart);
    if (const auto editions = chooseEditions(cellEditions(drawn), quilt); !editions.empty()) {
        std::size_t index = 0;
        std::erase_if(next.charts, [&](const auto&) { return editions[index++].replaced; });
    }
    std::ranges::sort(next.charts, paintsBelow);
    // A tap can zoom out. Keep the previous selection until the loader has
    // planned the new viewport, so a small resident page cannot flash over
    // its underlay. Reset and exclusions always take effect immediately.
    const auto& choice = !quilt.reference.empty() && desired_ && desired_->quilt &&
                         desired_->quilt->reference != quilt.reference ? *desired_->quilt : quilt;
    const auto waiting = [&](const auto& cells) {
        return std::ranges::find(cells, choice.reference) != cells.end();
    };
    if (!choice.reference.empty() && !waiting(next.pending) &&
        !waiting(next.missing) && !waiting(next.resourceLimited)) {
        const auto selected = std::ranges::find_if(next.charts, [&](const ActiveChart& item) {
            return item.chart->id() == choice.reference && item.role != ChartRole::fallback &&
                   (!item.chart->rasterPage || item.chart->rasterPage->hasPixels());
        });
        if (selected != next.charts.end()) {
            selected->role = ChartRole::preferred;
            std::rotate(selected, std::next(selected), next.charts.end());
            if (choice.single) next.charts.erase(next.charts.begin(), std::prev(next.charts.end()));
            else if (next.charts.back().chart->rasterPage) {
                // KAP textures paint beneath all vector geometry. Switch to
                // a raster quilt without changing any provider switches.
                std::erase_if(next.charts, [](const auto& item) { return !item.chart->rasterPage; });
            }
        }
    }
    const bool changed = next.charts != plan_.charts;
    plan_ = std::move(next);
    return changed;
}

std::vector<ChartStackEntry> ChartActivation::centerStack(Point center, ChartProviderSelection providers,
                                                          const ChartQuilt& quilt) const {
    auto stack = desired_ ? desired_->stack : std::vector<ChartStackEntry>{};
    std::erase_if(stack, [&](const auto& key) { return !providers.includesCell(key.id); });
    auto residents = residents_;
    std::erase_if(residents, [&](const auto* chart) { return !providers.includesCell(chart->id()); });
    const auto editions = chooseEditions(cellEditions(residents), quilt);
    for (std::size_t index = 0; index < residents.size(); ++index) {
        const auto* chart = residents[index];
        const auto& id = chart->id();
        auto key = std::ranges::find(stack, id, &ChartStackEntry::id);
        if (key != stack.end()) {
            // The decoded edition may supply more precise scale metadata.
            if (chart->compilationScale) key->scale = chart->compilationScale;
            continue;
        }
        if (desired_ && std::ranges::find(desired_->pinned, id) == desired_->pinned.end()) continue;
        if (const auto& page = chart->rasterPage) {
            if (!rasterCovers(page->raster, page->raster.bounds, center) &&
                !std::ranges::any_of(page->tiles, [&](const auto& tile) {
                    return tile && rasterCovers(tile->raster, tile->bounds, center);
                })) continue;
        } else if (!coverageContains(*chart, center)) continue;
        const auto& b = chart->bounds;
        const Bounds geographic{b.west / metersPerDegree, toGeographic({0, b.south}).latitude,
                                b.east / metersPerDegree, toGeographic({0, b.north}).latitude};
        showEdition(stack.emplace_back(id, chart->compilationScale, chart->usageBand, geographic,
                                       std::vector<std::uint8_t>{}, chart->name),
                    editions.empty() ? nullptr : &editions[index]);
    }
    return stack;
}

bool chartPageIntersects(const ChartMeshPage& page, Bounds viewport) {
    return viewport.valid() && overlapsArea(page.region, viewport);
}

bool chartMeshCovers(Bounds chartBounds, const std::optional<ChartMeshPage>& page, Bounds viewport) {
    if (!page) return true;
    if (!viewport.valid() || !chartBounds.valid()) return false;
    // An OSEA page also selects lights whose range reaches outside the
    // cell. Its query must cover the view even when the cell is off-screen.
    if (page->previewScale) chartBounds = viewport;
    const auto nearest = std::round((viewport.center().x - chartBounds.center().x) / worldWidth);
    for (const auto copy : {-1, 0, 1}) {
        const auto shift = (nearest + copy) * worldWidth;
        const Bounds overlap{std::max(viewport.west, chartBounds.west + shift),
                             std::max(viewport.south, chartBounds.south),
                             std::min(viewport.east, chartBounds.east + shift),
                             std::min(viewport.north, chartBounds.north)};
        if (!overlap.valid()) continue;
        auto region = page->region;
        const auto pageShift = std::round((overlap.center().x - region.center().x) / worldWidth) * worldWidth;
        region.west += pageShift;
        region.east += pageShift;
        if (!region.contains(overlap)) return false;
    }
    return true;
}

std::size_t residentBytes(const Chart& chart) {
    std::size_t bytes = sizeof(Chart) + chart.tiles.capacity() * sizeof(Tile) + chart.name.capacity() +
        chart.encSource.path.native().capacity() * sizeof(std::filesystem::path::value_type) + chart.encSource.fingerprint.capacity() + chart.inventoryId.capacity();
    if (chart.rasterPage) {
        const auto& page = *chart.rasterPage;
        for (const auto* tiles : {&page.tiles, &page.filteredTiles}) {
            bytes += tiles->capacity() * sizeof(std::shared_ptr<const ChartRasterTile>);
            for (const auto& tile : *tiles) bytes += sizeof(ChartRasterTile) + tile->raster.rgba.capacity();
        }
        return bytes + sizeof(page) + page.raster.rgba.capacity() +
            page.title.capacity() +
            page.producer.capacity() + page.edition.capacity() + page.revision.capacity() +
            page.publicationDate.capacity() + page.notice.capacity() + page.terms.capacity();
    }
    // The atlas is owned by the portrayal compiler and shared across its charts.
    for (const auto& tile : chart.tiles) {
        bytes += tile.vertices.capacityBytes() + tile.reliefRanges.capacity() * sizeof(ReliefRange) +
            tile.layoutRanges.capacity() * sizeof(LayoutRange) + tile.featureRanges.capacity() * sizeof(FeatureRange) +
            tile.visibilityControllers.capacity() * sizeof(VisibilityController);
    }
    return bytes;
}

void ResidentChartCache::pin(const std::string& cell) {
    pinned_.insert(cell);
}

void ResidentChartCache::add(const std::string& cell, std::size_t bytes) {
    auto& entry = entries_[cell];
    total_ = total_ - entry.bytes + bytes;
    entry.bytes = bytes;
    if (current_.contains(cell)) entry.shown = sequence_;
}

bool ResidentChartCache::retire(const std::string& cell) {
    const auto entry = entries_.find(cell);
    if (entry == entries_.end()) return false;
    total_ -= entry->second.bytes;
    entries_.erase(entry);
    return true;
}

void ResidentChartCache::show(const std::vector<std::string>& cells, std::span<const std::string> predicted) {
    previous_ = std::move(current_);
    reselect(cells, predicted);
}

void ResidentChartCache::reselect(const std::vector<std::string>& cells, std::span<const std::string> predicted) {
    ++sequence_;
    current_.clear();
    for (std::size_t rank = 0; rank < cells.size(); ++rank) {
        current_.try_emplace(cells[rank], rank);
        if (const auto found = entries_.find(cells[rank]); found != entries_.end()) found->second.shown = sequence_;
    }
    predicted_.clear();
    for (std::size_t rank = 0; rank < predicted.size(); ++rank) predicted_.try_emplace(predicted[rank], rank);
}

std::vector<std::string> ResidentChartCache::evict() {
    std::vector<std::string> retired;
    if (total_ <= budget_) return retired;

    using Rank = std::tuple<unsigned, std::size_t, std::uint64_t, std::string_view>;
    struct Candidate {
        Rank rank;
        decltype(entries_)::iterator entry;
    };
    const auto rankOf = [&](const std::string& cell, const Entry& entry) -> Rank {
        if (const auto current = current_.find(cell); current != current_.end()) return {0, current->second, 0, cell};
        if (const auto next = predicted_.find(cell); next != predicted_.end()) return {1, next->second, 0, cell};
        if (const auto previous = previous_.find(cell); previous != previous_.end()) return {2, previous->second, 0, cell};
        return {3, 0, sequence_ - entry.shown, cell};
    };
    std::vector<Candidate> candidates;
    candidates.reserve(entries_.size());
    std::size_t room = budget_;
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        const auto& [cell, entry] = *it;
        if (pinned_.contains(cell)) room -= std::min(room, entry.bytes);
        else candidates.push_back({rankOf(cell, entry), it});
    }
    std::ranges::sort(candidates, {}, &Candidate::rank);
    for (const auto& candidate : candidates) {
        const auto& [cell, entry] = *candidate.entry;
        if (entry.bytes <= room) {
            room -= entry.bytes;
        } else {
            total_ -= entry.bytes;
            retired.push_back(cell);
            entries_.erase(candidate.entry);
        }
    }
    return retired;
}

std::vector<std::string> ResidentChartCache::evictOffscreen(const std::unordered_set<std::string>& displayed) {
    std::vector<std::string> retired;
    std::erase_if(entries_, [&](const auto& entry) {
        if (current_.contains(entry.first) || pinned_.contains(entry.first) || displayed.contains(entry.first)) return false;
        retired.push_back(entry.first);
        total_ -= entry.second.bytes;
        return true;
    });
    std::ranges::sort(retired);
    return retired;
}

ChartTiles chartTiles(const Chart& chart) {
    ChartTiles result{&chart, {}};
    result.tiles.reserve(chart.tiles.size());
    for (const auto& tile : chart.tiles) {
        if (!tile.vertices.empty() && tile.bounds.valid()) result.tiles.push_back(&tile);
    }
    std::ranges::stable_sort(result.tiles, {}, &Tile::order);
    return result;
}

ViewFootprint::ViewFootprint(View view, Point size, double marginPixels)
    : view_(view), footprint_(viewportBounds(view, size, marginPixels)),
      half_{(size.x * 0.5 + marginPixels) * view.metersPerPixel, (size.y * 0.5 + marginPixels) * view.metersPerPixel},
      basis_(viewBasis(view)), groundMetresPerPixel_(groundMetresPerPixel(view)),
      oriented_(view.rotation != 0.0 || view.tilt != 0.0) {}

std::array<double, 3> ViewFootprint::shifts(Bounds bounds) const {
    const double nearest = std::round((view_.center.x - bounds.center().x) / worldWidth);
    return {(nearest - 1) * worldWidth, nearest * worldWidth, (nearest + 1) * worldWidth};
}

bool ViewFootprint::intersects(Bounds bounds, double shift) const {
    if (!bounds.intersects({footprint_.west - shift, footprint_.south, footprint_.east - shift, footprint_.north})) {
        return false;
    }
    if (!oriented_) return true;
    const auto center = bounds.center();
    const Point delta{center.x + shift - view_.center.x, center.y - view_.center.y};
    const Point half{(bounds.east - bounds.west) * 0.5, (bounds.north - bounds.south) * 0.5};
    // Once the world-axis bounds overlap, test the camera axes too.
    const auto within = [&](Point axis, double span) {
        return std::abs(dot(delta, axis)) <= span + std::abs(axis.x) * half.x + std::abs(axis.y) * half.y;
    };
    return within(basis_.horizontal, half_.x) && within(basis_.vertical, half_.y);
}

bool coverageContains(const Chart& chart, Point world) {
    if (!chart.bounds.valid()) return false;
    if (chart.meshPage && !chartMeshCovers(chart.bounds, chart.meshPage, {world.x, world.y, world.x, world.y})) {
        return false;
    }
    const double shift = std::round((world.x - chart.bounds.center().x) / worldWidth) * worldWidth;
    const Point point{world.x - shift, world.y};
    const auto inside = [&](Bounds bounds) {
        return point.x >= bounds.west && point.x <= bounds.east && point.y >= bounds.south && point.y <= bounds.north;
    };
    bool filled = false;
    for (const auto& tile : chart.tiles) {
        if (tile.order != coverageTileOrder || tile.vertices.empty()) continue;
        filled = true;
        if (!inside(tile.bounds)) continue;
        const Point local{point.x - tile.origin.x, point.y - tile.origin.y};
        for (std::size_t i = 0; i + 2 < tile.vertices.size(); i += 3) {
            const auto& a = tile.vertices[i];
            const auto& b = tile.vertices[i + 1];
            const auto& c = tile.vertices[i + 2];
            if (triangleContains({a.x, a.y}, {b.x, b.y}, {c.x, c.y}, local)) return true;
        }
    }
    return !filled && !chart.packClipped && (!chart.meshPage || !chart.meshPage->hasCoverageTiles) &&
           inside(chart.bounds);
}

const Chart* chartAt(std::span<const ActiveChart> charts, Point world) {
    for (auto entry = charts.rbegin(); entry != charts.rend(); ++entry) {
        if (coverageContains(*entry->chart, world)) return entry->chart;
    }
    return nullptr;
}

} // namespace chart

chart::ActivePlan::operator chart_api::chart::StackSummary() const {
    chart_api::chart::StackSummary out;
    out.pending = pending;
    out.charts.reserve(charts.size());
    for (const auto& item : charts) {
        const auto& c = *item.chart;
        const auto& page = c.rasterPage;
        const auto& version = c.sourcePackageVersion;
        const bool community = isCommunityChart(c.id());
        const bool depth = community && (version.starts_with("hydro-") || version.starts_with("grid-") ||
            version.starts_with("points-") || version.starts_with("syltgrid-"));
        const auto soundings = std::ranges::any_of(c.tiles, [](const Tile& t) { return t.layer == ChartLayer::soundings; });
        out.charts.push_back({c.id(), page && page->panelScale ? page->panelScale : c.compilationScale,
                              page ? std::optional<std::string>{page->depthUnits} : std::nullopt,
                              soundings, community, depth, c.atlas && c.atlas->basic});
    }
    return out;
}
