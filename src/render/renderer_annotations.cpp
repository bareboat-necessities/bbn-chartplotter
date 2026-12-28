/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"
#include "downloader/chart_provider.hpp"

namespace chart {
namespace {

// A source feature can have more than one portrayal location in a cell.
using AnchoredFeatureKey = std::tuple<std::size_t, double, std::uint64_t, double, double>;

AnchoredFeatureKey anchoredFeature(const ScreenAnnotation& entry, std::uint64_t feature) {
    return {entry.chartIndex, entry.shift, feature, entry.anchor.x, entry.anchor.y};
}

bool isPointSymbol(LayoutKind kind) {
    return kind == LayoutKind::aid || kind == LayoutKind::symbol;
}

std::uint64_t visibilityKey(const Chart& chart, std::uint64_t feature, LayoutKind kind) {
    const auto cell = std::hash<std::string_view>{}(chart.id());
    return (feature ^ (cell + 0x9e3779b97f4a7c15ULL + (feature << 6U) + (feature >> 2U))) * 31U +
        static_cast<unsigned>(kind);
}

std::uint64_t visibilityKey(const Chart& chart, const LayoutRange& range) {
    return visibilityKey(chart, range.visibility.feature ? range.visibility.feature : range.group, range.kind);
}

Bounds annotationBounds(const VisibleTile& draw, View view, ViewBasis basis, bool uprightOffsets = true,
                        float glyphScale = 1) {
    const Point origin{draw.tile->origin.x + draw.shift, draw.tile->origin.y};
    const auto vertices = draw.tile->vertices.range(draw.firstVertex, draw.vertexCount);
    Bounds bounds;
    for (const auto& vertex : vertices) {
        bounds.include(annotationPixel(vertex, origin, view, basis,
                                       chartOffsets(draw.tile->layer, uprightOffsets), glyphScale));
    }
    return bounds;
}

// Symbols and text sized in pixels around one point can change their size. Lines,
// and symbols sized on the ground or spread along a line, have to keep it.
bool resizable(const VisibleTile& draw, LayoutKind kind) {
    if (kind == LayoutKind::none || kind == LayoutKind::geometry) return false;
    const auto vertices = draw.tile->vertices.range(draw.firstVertex, draw.vertexCount);
    const auto corner = draw.tile->vertices[draw.firstVertex];
    return std::ranges::all_of(vertices, [&](const Vertex& vertex) {
        return vertex.x == corner.x && vertex.y == corner.y && vertex.offsetScale <= 0;
    });
}

} // namespace

void Renderer::Impl::setSymbolScale(double scale) {
    if (!std::isfinite(scale) || scale <= 0) throw std::invalid_argument("Invalid chart symbol scale");
    if (symbolScale_ == static_cast<float>(scale)) return;
    symbolScale_ = static_cast<float>(scale);
    selectedView_.reset();
}

bool Renderer::Impl::aidPastScale(const ChartTiles& chart, Point anchor, View view) const {
    const auto groundMpp = groundMetresPerPixel(view);
    // Charts of different scales can place one aid slightly differently.
    const auto tolerance = 2 * view.metersPerPixel;
    bool found = false;
    for (const auto* tile : chart.tiles) {
        const auto& bounds = tile->bounds;
        if (tile->layoutRanges.empty() || anchor.x < bounds.west - tolerance || anchor.x > bounds.east + tolerance ||
            anchor.y < bounds.south - tolerance || anchor.y > bounds.north + tolerance) continue;
        for (const auto& range : tile->layoutRanges) {
            const auto& feature = range.visibility;
            if (!isPointSymbol(range.kind) || !isMajorAid(feature.category)) continue;
            const auto corner = tile->vertices[range.firstVertex];
            if (std::hypot(tile->origin.x + corner.x - anchor.x, tile->origin.y + corner.y - anchor.y) > tolerance) continue;
            // Only the producer's scale limit makes room for a coarser chart.
            // An aid that is drawn, or hidden by a display setting, does not.
            if (visibilityDecision(feature, groundMpp, display_.visibility) != VisibilityRejection::sourceScale) return false;
            found = true;
        }
    }
    return found;
}

Renderer::Impl::HigherCoverage Renderer::Impl::higherCoverage(std::size_t chartIndex, Point anchor,
                                                             const VisibilityMetadata& feature, View view) const {
    // Attached marks and captions follow the aid at the same place.
    const bool aid = (isNavigationAid(feature.category) || feature.parent) &&
        !isCommunityChart(active_[chartIndex]->chart->id());
    auto result = HigherCoverage::none;
    for (auto i = active_.size(); i > chartIndex + 1; --i) {
        const auto& chart = *active_[i - 1]->chart;
        if (chart.rasterPage) continue;
        const auto shift = std::round((anchor.x - chart.bounds.center().x) / worldWidth) * worldWidth;
        const Point local{anchor.x - shift, anchor.y};
        if (chart.bounds.west <= local.x && local.x <= chart.bounds.east &&
            chart.bounds.south <= local.y && local.y <= chart.bounds.north &&
            coverageContains(chart, anchor)) {
            if (!aid || !aidPastScale(*active_[i - 1], local, view)) return HigherCoverage::covered;
            result = HigherCoverage::aidPastScale;
        }
    }
    return result;
}

void Renderer::Impl::inspectAnnotation(const Chart& chart, LayoutKind kind, Bounds bounds, VisibilityCause cause,
                                        double scaleLimit) {
    if (!visibilityProbe_ || visibilityFindings_.size() >= 16) return;
    const auto [x, y] = *visibilityProbe_;
    if (bounds.intersects({x - 6, y - 6, x + 6, y + 6})) {
        visibilityFindings_.push_back({chart.name, cause, kind, scaleLimit});
    }
}

void Renderer::Impl::sizeLightFigures(const ViewFootprint& footprint, Bounds screen) {
    const auto view = footprint.view();
    const auto basis = viewBasis(view);
    const auto groundMpp = groundMetresPerPixel(view);
    const auto pixel = [&](Point world) { return Point{world.x / view.metersPerPixel, world.y / view.metersPerPixel}; };
    std::vector<std::size_t> figures;
    std::vector<Point> lights;
    for (std::size_t i = 0; i < screenAnnotations_.size(); ++i) {
        const auto& entry = screenAnnotations_[i];
        if (!entry.figure || !entry.position) continue;
        figures.push_back(i);
        lights.push_back(pixel(entry.anchor));
    }
    if (figures.empty()) return;

    // Lights beyond the edge also crowd the rings on screen. Without them a
    // ring would change its size while the chart is panned.
    const ViewFootprint surroundings(view, {screen.east - screen.west, screen.north - screen.south}, lightCrowdingPixels);
    forEachVisibleTile(active_, surroundings, [&](std::size_t chartIndex, const Tile& tile, double shift) {
        if (tile.layer != ChartLayer::symbols || !display_.shows(tile.layer, tile.soundingUnit)) return;
        for (const auto& range : tile.layoutRanges) {
            if (range.kind != LayoutKind::geometry) continue;
            const auto corner = tile.vertices[range.firstVertex];
            if (!isDisplayFigure(corner)) continue;
            const Point anchor{tile.origin.x + shift + corner.x, tile.origin.y + corner.y};
            const auto position = annotationPixel({}, anchor, view, basis);
            if (screen.contains({position.x, position.y, position.x, position.y}) ||
                !surroundings.intersects({anchor.x, anchor.y, anchor.x, anchor.y}, 0)) continue;
            const auto* controller = tile.geometryController(range);
            const auto& light = controller ? controller->visibility : range.visibility;
            if (evaluateVisibility(light, groundMpp, display_.visibility).rejected ||
                higherCoverage(chartIndex, anchor, light, view) == HigherCoverage::covered) continue;
            lights.push_back(pixel(anchor));
        }
    });
    const auto scales = lightFigureScales(lights, figures.size(), groundMpp);
    for (std::size_t i = 0; i < figures.size(); ++i) {
        auto& entry = screenAnnotations_[figures[i]];
        const auto& tile = *annotationDraws_[entry.firstDraw].draw.tile;
        // The prepared figure already shrinks beyond its compilation scale.
        const auto corner = tile.vertices[annotationDraws_[entry.firstDraw].draw.firstVertex];
        const auto drawn = std::clamp(std::abs(corner.offsetScale) / view.metersPerPixel, double{corner.v}, 1.0);
        entry.glyphScale = static_cast<float>(std::min(1.0, scales[i] / drawn));
    }
}

void Renderer::Impl::selectChartAnnotations(const ViewFootprint& footprint, ViewBasis basis, Bounds screen,
                                             bool relief, bool world, bool showLabels) {
    const auto start = Clock::now();
    const auto view = footprint.view();
    const double groundMpp = groundMetresPerPixel(view);
    const auto settings = display_.visibility;
    auto& candidates = screenAnnotations_;
    auto& draws = annotationDraws_;
    auto& ordered = annotationOrder_;
    auto& freeDraws = freeAnnotationDraws_;
    auto& paint = annotationPaint_;
    candidates.clear();
    draws.clear();
    ordered.clear();
    reliefMoorings_.clear();
    freeDraws.clear();
    paint.clear();
    visibleHistory_.clear();
    std::unordered_map<std::uint64_t, std::size_t> groups;
    std::map<AnchoredFeatureKey, std::size_t> hazardDepthGroups;
    std::map<AnchoredFeatureKey, std::size_t> bodies;
    std::size_t lastChart = active_.size();
    double lastShift{};
    std::uint64_t syntheticGroup = std::uint64_t{1} << 32U;
    std::size_t sequence{}, optionalCount{};
    bool pressured = false;
    bool reordered = false;
    bool chartGeometry = false;
    const bool probe = visibilityProbe_.has_value();
    const auto hazardGeneralization = settings.mode == DeclutterMode::full ? 0.0 :
        std::clamp(std::log2(std::max(1.0, groundMpp / 2)) / 2, 0.0, 1.0);

    const auto isHazard = [](const ScreenAnnotation& entry) {
        return isPointSymbol(entry.kind) &&
            (entry.carriesHazard || entry.visibility.category == VisibilityClass::hazard);
    };
    const bool everyHazard = settings.mode == DeclutterMode::full;
    const auto requiredAnnotation = [&](const ScreenAnnotation& entry) {
        return entry.visibility.mandatory || (everyHazard && isHazard(entry));
    };
    const auto priorityRank = [&](const ScreenAnnotation& entry) {
        return std::tuple{-entry.priority, entry.rank, active_.size() - entry.chartIndex,
                          entry.stable, entry.anchor.x, entry.anchor.y, entry.order};
    };
    const auto compare = [&](std::size_t a, std::size_t b) {
        return std::tuple{priorityRank(candidates[a]), a} < std::tuple{priorityRank(candidates[b]), b};
    };
    std::set<std::size_t, decltype(compare)> optionalPriority(compare);
    const auto assessment = [&](const VisibilityMetadata& feature, std::uint64_t stable) {
        return evaluateVisibility(feature, groundMpp, settings, recentlyVisible_.contains(stable));
    };
    const auto explain = [&](const Chart& chart, const LayoutRange& range, const VisibleTile& draw,
                             VisibilityAssessment decision, float tileLimit = 0) {
        if (!probe || visibilityFindings_.size() >= 16) return;
        auto cause = VisibilityCause::scale;
        switch (decision.reason()) {
        case VisibilityRejection::none: break;
        case VisibilityRejection::sourceScale:
            cause = range.visibility.source == ScaleSource::s101 ? VisibilityCause::scaleMinimum
                                                                 : VisibilityCause::sourceScamin;
            break;
        case VisibilityRejection::ruleScale: cause = VisibilityCause::portrayalScale; break;
        case VisibilityRejection::compilationScale: cause = VisibilityCause::compilationScale; break;
        case VisibilityRejection::semanticScale: cause = VisibilityCause::semanticScale; break;
        case VisibilityRejection::displayMode: cause = VisibilityCause::displayMode; break;
        }
        inspectAnnotation(chart, range.kind, annotationBounds(draw, view, basis, relief), cause,
                          decision.rejected ? decision.limit : tileLimit);
    };
    const auto addDraw = [&](std::size_t index, const VisibleTile& draw) {
        auto& candidate = candidates[index];
        // Light figures belong to their aid and paint above the whole chart.
        const bool geometry = !relief && candidate.kind == LayoutKind::geometry && !candidate.figure;
        chartGeometry |= geometry;
        const AnnotationDraw item{draw, index, sequence++, geometry ? visible_.size() : noAnnotation,
                                  candidate.firstDraw};
        if (freeDraws.empty()) {
            candidate.firstDraw = draws.size();
            draws.push_back(item);
        } else {
            candidate.firstDraw = freeDraws.back();
            freeDraws.pop_back();
            draws[candidate.firstDraw] = item;
        }
    };
    const auto limitCandidate = [&](const ScreenAnnotation& entry) {
        ++visibilityReport_.limitedAnnotations;
        if (probe) inspectAnnotation(*active_[entry.chartIndex]->chart, entry.kind, entry.pixels,
                                     VisibilityCause::annotationBudget);
    };
    const auto admit = [&](ScreenAnnotation entry) -> std::optional<std::size_t> {
        if (entry.visibility.mandatory || optionalCount < maxOptionalAnnotations) {
            const auto index = candidates.size();
            candidates.push_back(entry);
            if (!entry.visibility.mandatory) {
                ++optionalCount;
                if (pressured) optionalPriority.insert(index);
            }
            return index;
        }
        // Allocate an ordered admission index only when the optional budget fills.
        // Required marks never enter it.
        if (!pressured) {
            pressured = true;
            for (std::size_t index = 0; index < candidates.size(); ++index) {
                if (!candidates[index].visibility.mandatory) optionalPriority.insert(index);
            }
        }
        const auto lowest = std::prev(optionalPriority.end());
        const auto index = *lowest;
        const auto& displaced = candidates[index];
        if (!(priorityRank(entry) < priorityRank(displaced))) {
            limitCandidate(entry);
            return {};
        }
        limitCandidate(displaced);
        optionalPriority.erase(lowest);
        if (displaced.hazardDepth) {
            hazardDepthGroups.erase(anchoredFeature(displaced, displaced.visibility.feature));
        } else if (displaced.chartIndex == lastChart && displaced.shift == lastShift) {
            groups.erase(displaced.order);
        }
        for (auto item = displaced.firstDraw; item != noAnnotation; item = draws[item].next) {
            draws[item].annotation = noAnnotation;
            freeDraws.push_back(item);
        }
        candidates[index] = entry;
        optionalPriority.insert(index);
        reordered = true;
        return index;
    };
    const auto collect = [&](const LayoutRange& range, const VisibleTile& draw, bool moored, bool figure = false) {
        const auto chartIndex = *draw.chartIndex;
        const auto& chart = *active_[chartIndex]->chart;
        const auto& tile = *draw.tile;
        auto feature = range.visibility;
        const bool geographical = feature.category == VisibilityClass::geographic ||
                                  feature.category == VisibilityClass::majorGeographic;
        if (!feature.mandatory && geographical && !showLabels) return;
        // The catalogue emits unit-specific digits on the symbols layer.
        // Keep the hazard body and its depth readout as separate footprints.
        const bool hazardDepth = settings.mode != DeclutterMode::full && feature.feature != 0 &&
            tile.layer == ChartLayer::symbols &&
            tile.soundingUnit != SoundingUnit::any && isPointSymbol(range.kind) &&
            (feature.category == VisibilityClass::hazard || feature.category == VisibilityClass::localMark);
        if ((!lightFigures_ && figure) || (!chartText_ && !hazardDepth &&
            (range.kind == LayoutKind::navigationText || range.kind == LayoutKind::name ||
             range.kind == LayoutKind::berthName || range.kind == LayoutKind::text))) return;
        const auto kind = hazardDepth ? LayoutKind::text : range.kind;
        if (hazardDepth) {
            feature.mandatory = false;
            feature.category = VisibilityClass::sounding;
        }
        ++visibilityReport_.annotationCandidates;
        if (world && groundMpp > 2'000 && !feature.mandatory &&
            feature.category != VisibilityClass::majorGeographic) {
            ++visibilityReport_.semanticAnnotations;
            if (probe) inspectAnnotation(chart, range.kind, annotationBounds(draw, view, basis, relief),
                                         VisibilityCause::worldView);
            return;
        }
        const auto stable = hazardDepth ? visibilityKey(chart, feature.feature, kind) : visibilityKey(chart, range);
        if (const auto decision = assessment(feature, stable); decision.rejected) {
            if (decision.reason() == VisibilityRejection::sourceScale ||
                decision.reason() == VisibilityRejection::ruleScale) {
                ++visibilityReport_.scaleAnnotations;
            } else {
                ++visibilityReport_.semanticAnnotations;
            }
            explain(chart, range, draw, decision);
            return;
        }
        if (lastChart != chartIndex || lastShift != draw.shift) {
            groups.clear();
            lastChart = chartIndex;
            lastShift = draw.shift;
        }
        const auto& corner = tile.vertices[draw.firstVertex];
        const Point anchor{tile.origin.x + draw.shift + corner.x, tile.origin.y + corner.y};
        // Unloaded anchors must not win label collisions on the page
        // edge. A sector or line may start outside and cross the page.
        if (chart.meshPage && kind != LayoutKind::geometry &&
            !chartPageIntersects(*chart.meshPage, {anchor.x, anchor.y, anchor.x, anchor.y})) return;
        using enum SymbolAtlas::PointDetail;
        auto detail = none;
        if (isPointSymbol(kind) && tile.layer == ChartLayer::symbols && chart.atlas) {
            const auto& details = chart.atlas->detailSymbols;
            const auto found = std::ranges::find_if(details, [&](const SymbolAtlas::DetailSymbol& symbol) {
                return corner.u == symbol.u && corner.v == symbol.v;
            });
            if (found != details.end()) detail = found->detail;
        }
        const bool compactable = hazardGeneralization > 0 && isPointSymbol(kind) &&
            std::ranges::all_of(tile.vertices.range(draw.firstVertex, draw.vertexCount),
                [&](const Vertex& vertex) {
                    return vertex.x == corner.x && vertex.y == corner.y && vertex.offsetScale <= 0;
                });
        const auto group = kind == LayoutKind::geometry ? syntheticGroup++ : range.group;
        const AnchoredFeatureKey depthKey{chartIndex, draw.shift, feature.feature, anchor.x, anchor.y};
        std::optional<std::size_t> grouped;
        if (hazardDepth) {
            if (const auto found = hazardDepthGroups.find(depthKey); found != hazardDepthGroups.end()) {
                grouped = found->second;
            }
        } else if (const auto found = groups.find(group); found != groups.end()) {
            grouped = found->second;
        }
        if (grouped) {
            auto& candidate = candidates[*grouped];
            candidate.pixels.merge(annotationBounds(draw, view, basis, relief, candidate.fullScale));
            candidate.compactable &= compactable && candidate.anchor == anchor;
            if (candidate.detail == none) candidate.detail = detail;
            if (!candidate.visibility.mandatory) {
                if (pressured) optionalPriority.erase(*grouped);
                candidate.visibility.mandatory = feature.mandatory;
                if (feature.mandatory) --optionalCount;
                candidate.priority = std::max(candidate.priority, visibilityPriority(feature, groundMpp));
                if (pressured && !feature.mandatory) optionalPriority.insert(*grouped);
            }
            candidate.moored |= moored;
            addDraw(*grouped, draw);
            return;
        }
        // Associated geometry inherits coverage at its controlling symbol. The first
        // point of a sector triangle is not necessarily the light's position.
        const auto coverage = feature.dependentGeometry ? HigherCoverage::none
                                                        : higherCoverage(chartIndex, anchor, feature, view);
        if (coverage == HigherCoverage::covered) {
            ++visibilityReport_.coveredAnnotations;
            if (probe) inspectAnnotation(chart, range.kind, annotationBounds(draw, view, basis, relief),
                                         VisibilityCause::coverage);
            return;
        }
        const auto scale = symbolScale_ != 1 && resizable(draw, kind) ? symbolScale_ : 1.0F;
        const auto bounds = annotationBounds(draw, view, basis, relief, scale);
        if (!bounds.intersects(screen) && !isPointSymbol(kind)) return;
        const auto rank = std::isfinite(range.rank) ? range.rank : std::numeric_limits<float>::max();
        if (const auto index = admit({chartIndex, draw.shift, group, stable, anchor, bounds, rank, kind,
                                     range.movable, feature,
                                     hazardDepth ? hazardDepthPriority : visibilityPriority(feature, groundMpp), {}, 0,
                                     false, noAnnotation, tile.geometryController(range), hazardDepth, compactable,
                                     detail, scale, scale})) {
            candidates[*index].association = *index + 1;
            candidates[*index].moored = moored;
            candidates[*index].figure = figure;
            candidates[*index].standsIn = coverage == HigherCoverage::aidPastScale;
            if (hazardDepth) hazardDepthGroups.emplace(depthKey, *index);
            else groups.emplace(group, *index);
            addDraw(*index, draw);
        }
    };

    // A light's figure and its rays with a map length can share one range.
    enum class Linework : std::uint8_t { all, figures };
    const auto collectLinework = [&](const LayoutRange& range, const VisibleTile& draw, Linework linework) {
        const auto& vertices = draw.tile->vertices;
        const auto end = draw.firstVertex + draw.vertexCount;
        for (auto first = draw.firstVertex; first < end;) {
            const auto start = vertices[first];
            const bool figure = isDisplayFigure(start);
            auto last = first + 3;
            for (; last < end; last += 3) {
                const auto next = vertices[last];
                if (isDisplayFigure(next) != figure || (figure && (next.x != start.x || next.y != start.y))) break;
            }
            if (figure || linework == Linework::all) {
                auto part = draw;
                part.firstVertex = first;
                part.vertexCount = last - first;
                collect(range, part, false, figure);
            }
            first = last;
        }
    };

    // Avoid uploading hidden coverage and area meshes at the expense of
    // terrain. Keep the chart for startup, disabled surfaces and transparency.
    // Automatic tilt and exploration show the seabed beneath chart annotations.
    // Until that surface is drawn, the flat fills keep their display base.
    const bool seabedView = relief && !protectsNauticalCoverage(view) && !visibleTerrain_.empty() &&
        view.relief.showWater && view.relief.opacity > 0.0F;
    const bool showFills = protectsNauticalCoverage(view) || depthFormat_ == VK_FORMAT_UNDEFINED ||
        wantedTerrain_.empty() || visibleTerrain_.empty() || view.relief.opacity < 1.0F ||
        !view.relief.showLand || !view.relief.showWater;

    // The symbol margin admits neighbouring lights and text. Plain fills
    // and narrow strokes need only their own overhang. Check unannotated
    // edge batches only, retaining the full margin for world-sized marks.
    const ViewFootprint ink(view, {screen.east - screen.west, screen.north - screen.south}, 8);
    const auto narrow = [](const TileVertices& vertices) {
        if (vertices.format() == VertexFormat::glyph) return false;
        if (vertices.format() != VertexFormat::general) return true;
        // Negative scales cap offsets at the reference size. Leave two
        // pixels for antialiasing and projected-coordinate rounding.
        return std::ranges::all_of(vertices.expanded(), [](const Vertex& vertex) {
            return vertex.offsetScale <= 0 && std::abs(vertex.offsetX) + std::abs(vertex.offsetY) <= 6;
        });
    };

    // Areas and lines stay in chart paint order. Only annotated ranges are
    // reordered for collision arbitration, then emitted in their original order.
    forEachVisibleTile(active_, footprint, [&](std::size_t chartIndex, const Tile& tile, double shift) {
        if (!relief && !probe && !view.tilt && tile.layoutRanges.empty() &&
            !ink.intersects(tile.bounds, shift) && narrow(tile.vertices)) return;
        const auto makeDraw = [&](std::uint32_t first, std::uint32_t count) {
            return VisibleTile{&tile, shift, first, count, {}, {}, chartIndex};
        };
        if (relief && showFills && tile.layer == ChartLayer::coverage &&
            (protectsNauticalCoverage(view) || display_.shows(ChartLayer::coverage))) {
            // M_COVR/DataCoverage already subtracts the chart's no-data
            // rings. Keep its geometry even if the coverage layer is hidden.
            visible_.push_back(makeDraw(0, static_cast<std::uint32_t>(tile.vertices.size())));
            return;
        }
        if (!display_.shows(tile.layer, tile.soundingUnit)) {
            ++visibilityReport_.layerTiles;
            if (probe && (tile.soundingUnit == SoundingUnit::any || tile.soundingUnit == display_.soundingUnit)) {
                for (const auto& range : tile.layoutRanges) {
                    if (visibilityFindings_.size() >= 16) break;
                    const auto draw = makeDraw(range.firstVertex, range.vertexCount);
                    inspectAnnotation(*active_[chartIndex]->chart, range.kind,
                                      annotationBounds(draw, view, basis, relief), VisibilityCause::layer);
                }
            }
            return;
        }
        if (!probe && settings.mode != DeclutterMode::full && tile.maxStandardMpp > 0 &&
            groundMpp > tile.maxStandardMpp) {
            visibilityReport_.annotationCandidates += tile.layoutRanges.size();
            visibilityReport_.semanticAnnotations += tile.layoutRanges.size();
            return;
        }
        if (!relief) {
            std::uint32_t first = 0;
            for (const auto& range : tile.layoutRanges) {
                if (!world && range.firstVertex > first) visible_.push_back(makeDraw(first, range.firstVertex - first));
                first = range.firstVertex + range.vertexCount;
                const auto draw = makeDraw(range.firstVertex, range.vertexCount);
                if (range.kind == LayoutKind::geometry) collectLinework(range, draw, Linework::all);
                else collect(range, draw, false);
            }
            if (!world && first < tile.vertices.size()) {
                visible_.push_back(makeDraw(first, static_cast<std::uint32_t>(tile.vertices.size()) - first));
            }
            return;
        }

        if (showFills) {
            for (const auto& range : tile.reliefRanges) {
                if (range.kind == ReliefKind::area) visible_.push_back(makeDraw(range.firstVertex, range.vertexCount));
            }
        }
        if (tile.layer == ChartLayer::contours && seabedView) {
            // Over the seabed, contours, area boundaries and other chart
            // linework would float at sea level. Only names and aids remain.
            for (const auto& range : tile.layoutRanges) {
                if (!probe || visibilityFindings_.size() >= 16) break;
                inspectAnnotation(*active_[chartIndex]->chart, range.kind,
                                  annotationBounds(makeDraw(range.firstVertex, range.vertexCount), view, basis, relief),
                                  VisibilityCause::reliefView);
            }
            return;
        }
        if (tile.layer == ChartLayer::contours) {
            // Explicit chart contours, including derived ENC safety contours,
            // stay in the nautical overlay even when the relief supplies the fill.
            const VisibilityMetadata feature{.category = VisibilityClass::routing};
            if (tile.layoutRanges.empty() && !tile.vertices.empty()) {
                const auto count = static_cast<std::uint32_t>(tile.vertices.size());
                collect({0, 0, count, 0, LayoutKind::geometry, false, feature}, makeDraw(0, count), false);
                return;
            }
        }

        auto eligible = tile.reliefRanges.begin();
        for (const auto& range : tile.layoutRanges) {
            const auto end = range.firstVertex + range.vertexCount;
            while (eligible != tile.reliefRanges.end() && eligible->firstVertex + eligible->vertexCount <= range.firstVertex) {
                ++eligible;
            }
            const auto allowed = [&](const ReliefRange& tag) {
                switch (tag.kind) {
                case ReliefKind::geographicLabel: return true;
                case ReliefKind::buoy: return view.relief.showAids && groundMpp <= reliefBuoyGroundLimit;
                case ReliefKind::lighthouse: return view.relief.showAids;
                case ReliefKind::area: break;
                }
                return false;
            };
            // Rings and sectors belong to the buoys and lighthouses layer.
            // They follow their light, which must itself be shown there.
            if (range.kind == LayoutKind::geometry && tile.layer == ChartLayer::symbols) {
                const bool base = !seabedView && range.visibility.mandatory;
                if (base || view.relief.showAids) {
                    collectLinework(range, makeDraw(range.firstVertex, range.vertexCount),
                                    base ? Linework::all : Linework::figures);
                    continue;
                }
            }
            // Nautical 3D keeps the display base, including the safety contour,
            // above its opaque chart fills.
            if (!seabedView && (range.visibility.mandatory || tile.layer == ChartLayer::contours)) {
                collect(range, makeDraw(range.firstVertex, range.vertexCount), false);
                continue;
            }
            bool tagged = false;
            for (auto tag = eligible; tag != tile.reliefRanges.end() && tag->firstVertex < end; ++tag) {
                if (!allowed(*tag)) continue;
                tagged = true;
                const auto begin = std::max(tag->firstVertex, range.firstVertex);
                const auto last = std::min(tag->firstVertex + tag->vertexCount, end);
                collect(range, makeDraw(begin, last - begin), seabedView && tag->kind == ReliefKind::buoy);
            }
            if (!tagged && probe && visibilityFindings_.size() < 16) {
                const auto draw = makeDraw(range.firstVertex, range.vertexCount);
                inspectAnnotation(*active_[chartIndex]->chart, range.kind, annotationBounds(draw, view, basis, relief),
                                  VisibilityCause::reliefView);
            }
        }
    }, &visibilityReport_.scaleTiles, [&](std::size_t chartIndex, const Tile& tile, double shift) {
        if (!display_.shows(tile.layer, tile.soundingUnit)) return;
        visibilityReport_.annotationCandidates += tile.layoutRanges.size();
        visibilityReport_.scaleAnnotations += tile.layoutRanges.size();
        if (!probe) return;
        const auto& chart = *active_[chartIndex]->chart;
        for (const auto& range : tile.layoutRanges) {
            if (visibilityFindings_.size() >= 16) break;
            const VisibleTile draw{&tile, shift, range.firstVertex, range.vertexCount, {}, {}, chartIndex};
            explain(chart, range, draw, assessment(range.visibility, visibilityKey(chart, range)), tile.maxMetersPerPixel);
        }
        if (tile.layoutRanges.empty() && visibilityFindings_.size() < 16) {
            Bounds pixels;
            for (const double x : {tile.bounds.west, tile.bounds.east}) {
                for (const double y : {tile.bounds.south, tile.bounds.north}) {
                    const auto p = logicalPixelAtProjected(view, basis, {}, {x + shift, y});
                    pixels.include({p.x, -p.y});
                }
            }
            inspectAnnotation(chart, LayoutKind::none, pixels, VisibilityCause::scale, tile.maxMetersPerPixel);
        }
    });

    reliefAreaCount_ = visible_.size();
    optionalPriority.clear();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto& entry = candidates[i];
        if (entry.visibility.feature && isPointSymbol(entry.kind) && !entry.visibility.dependentGeometry) {
            bodies.try_emplace(anchoredFeature(entry, entry.visibility.feature), i);
        }
    }
    const auto bodyAt = [&](const ScreenAnnotation& entry, std::uint64_t feature) -> std::optional<std::size_t> {
        const auto it = bodies.find(anchoredFeature(entry, feature));
        if (it == bodies.end()) return {};
        return it->second;
    };
    const auto parentOf = [&](const ScreenAnnotation& entry, std::uint64_t feature) -> std::optional<std::size_t> {
        if (!feature) return {};
        if (const auto exact = bodyAt(entry, feature)) return exact;
        // Sectors and linked annotations may have an anchor displaced from
        // their parent. Keep that fallback separate from self-ownership.
        constexpr auto first = -std::numeric_limits<double>::infinity();
        const auto it = bodies.lower_bound({entry.chartIndex, entry.shift, feature, first, first});
        if (it == bodies.end()) return {};
        const auto& [chart, shift, id, x, y] = it->first;
        if (chart != entry.chartIndex || shift != entry.shift || id != feature) return {};
        return it->second;
    };
    const auto ownerOf = [&](std::size_t index) -> std::optional<std::size_t> {
        const auto& entry = candidates[index];
        auto owner = index;
        // Encoded references can be cyclic or incomplete. Ignore unresolved
        // optional dependencies and cap traversal of malformed chains.
        for (unsigned hop = 0; hop < 8; ++hop) {
            const auto& node = candidates[owner];
            const auto id = node.visibility.parent;
            const auto parent = id && id != node.visibility.feature ? parentOf(node, id)
                : bodyAt(node, node.visibility.feature);
            if (parent && *parent == owner) return owner;
            if (!parent) return entry.visibility.parent ? std::nullopt : std::optional{index};
            owner = *parent;
        }
        return {};
    };
    const auto offscreenController = [&](ScreenAnnotation& entry) {
        const auto* controller = entry.controller;
        if (!controller || controller->visibility.feature != entry.visibility.parent) return false;
        const Point anchor{controller->anchor.x + entry.shift, controller->anchor.y};
        if (!std::isfinite(anchor.x) || !std::isfinite(anchor.y)) return false;
        if (footprint.intersects({anchor.x, anchor.y, anchor.x, anchor.y}, 0)) return false;
        const auto coverage = higherCoverage(entry.chartIndex, anchor, controller->visibility, view);
        if (coverage == HigherCoverage::covered) return false;
        entry.standsIn = coverage == HigherCoverage::aidPastScale;
        const auto& chart = *active_[entry.chartIndex]->chart;
        const auto eligible = [&](const VisibilityMetadata& symbol) {
            if (world && groundMpp > 2'000 && !symbol.mandatory &&
                symbol.category != VisibilityClass::majorGeographic) return false;
            const bool retained = recentlyVisible_.contains(visibilityKey(chart, symbol.feature, LayoutKind::aid)) ||
                recentlyVisible_.contains(visibilityKey(chart, symbol.feature, LayoutKind::symbol));
            return !evaluateVisibility(symbol, groundMpp, settings, retained).rejected;
        };
        const auto& primary = controller->visibility;
        if (primary.parent && primary.parent != primary.feature) {
            const auto support = parentOf(entry, primary.parent);
            if (support) {
                const auto owner = ownerOf(*support);
                if (!owner || !candidates[*owner].position) return false;
            } else if (controller->support.feature != primary.parent || !eligible(controller->support)) {
                return false;
            }
        }
        return eligible(primary);
    };

    for (std::size_t i = 0; i < candidates.size(); ++i) {
        auto& entry = candidates[i];
        if (entry.hazardDepth) {
            if (const auto body = bodyAt(entry, entry.visibility.feature)) {
                entry.association = *body + 1;
            }
        }
        if (!isPointSymbol(entry.kind)) continue;
        const auto owner = ownerOf(i);
        if (!owner && !entry.visibility.mandatory) {
            entry.obsolete = true;
            if (probe) inspectAnnotation(*active_[entry.chartIndex]->chart, entry.kind, entry.pixels,
                                         VisibilityCause::hiddenParent);
            continue;
        }
        if (!owner || *owner == i) continue;
        entry.association = *owner + 1;
        auto& body = candidates[*owner];
        body.pixels.merge(entry.pixels);
        body.compactable &= entry.compactable && body.anchor == entry.anchor;
        if (body.detail == SymbolAtlas::PointDetail::none) body.detail = entry.detail;
        body.priority = std::max(body.priority, entry.priority);
        body.visibility.mandatory |= entry.visibility.mandatory;
        body.carriesAid |= isNavigationAid(entry.visibility.category);
        if (entry.visibility.category == VisibilityClass::hazard) {
            body.rank = isHazard(body) ? std::min(body.rank, entry.rank) : entry.rank;
            body.carriesHazard = true;
        }
    }

    if (hazardGeneralization > 0) {
        using enum SymbolAtlas::PointDetail;
        std::size_t required = 0;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto& entry = candidates[i];
            const bool requiredMark = requiredAnnotation(entry) &&
                (entry.visibility.category == VisibilityClass::hazard || entry.detail != none);
            if (!(requiredMark || entry.detail == shoreline) || !entry.compactable || entry.obsolete ||
                entry.association != i + 1 || !entry.pixels.intersects(screen)) continue;
            ordered.push_back(i);
            required += requiredMark;
        }
        if (required > 1) {
            // Reserve unscaled footprints for every marker before sizing
            // any of them so both sides of an overlap get the same treatment.
            screenLayout_.reset(screen);
            for (const auto i : ordered) {
                if (requiredAnnotation(candidates[i])) screenLayout_.reserve(candidates[i].pixels, i + 1);
            }
        }
        const double maximumReduction = settings.mode == DeclutterMode::overview ? 0.42 : 0.38;
        for (const auto i : ordered) {
            auto& entry = candidates[i];
            const auto overlap = required > 1 && requiredAnnotation(entry)
                ? screenLayout_.overlapFraction(entry.pixels, i + 1) : 0.0;
            const auto reduction = std::max(entry.detail == shoreline ? 0.22 : 0.0,
                                            std::min(overlap, maximumReduction));
            if (reduction == 0) continue;
            const auto origin = annotationPixel({}, entry.anchor, view, basis);
            // A required marker anchored beyond the screen can still have a
            // visible edge. Leave that edge at its original size.
            if (!screen.contains({origin.x, origin.y, origin.x, origin.y})) continue;
            const auto scale = static_cast<float>(1 - hazardGeneralization * reduction);
            entry.glyphScale = entry.fullScale * scale;
            auto& box = entry.pixels;
            box = {std::lerp(origin.x, box.west, scale), std::lerp(origin.y, box.south, scale),
                   std::lerp(origin.x, box.east, scale), std::lerp(origin.y, box.north, scale)};
        }
        ordered.clear();
    }

    // Larger numerals need more room between them.
    soundingGrid_.reset(view.metersPerPixel, soundingSpacingPixels(groundMpp, settings) * std::max(1.0F, symbolScale_));
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto& entry = candidates[i];
        if (entry.kind == LayoutKind::sounding && !entry.visibility.mandatory && entry.pixels.intersects(screen)) {
            soundingGrid_.consider(entry.anchor, entry.rank, entry.stable, i, entry.visibility.isolatedSounding);
        }
        if (!entry.obsolete) ordered.push_back(i);
    }
    std::ranges::sort(ordered, {}, [&](std::size_t index) {
        const auto& candidate = candidates[index];
        // Hazard bodies outrank their depths, so each is placed before its readout.
        const bool dependent = !candidate.hazardDepth &&
            (candidate.association != index + 1 || candidate.visibility.dependentGeometry ||
             (!isPointSymbol(candidate.kind) && candidate.visibility.parent != 0));
        return std::tuple{dependent, priorityRank(candidate)};
    });

    std::unordered_set<std::uint64_t> placedRouteNames;
    screenLayout_.reset(screen, chartLayoutObstacles_);
    for (const auto i : ordered) {
        auto& entry = candidates[i];
        const auto inspect = [&](VisibilityCause cause) {
            if (probe) inspectAnnotation(*active_[entry.chartIndex]->chart, entry.kind, entry.pixels, cause);
        };
        if (isPointSymbol(entry.kind) && entry.association != i + 1) {
            const auto& owner = candidates[entry.association - 1];
            entry.position = owner.position;
            entry.glyphScale = owner.glyphScale;
            continue;
        }
        if (entry.hazardDepth && entry.association != i + 1) {
            const auto& body = candidates[entry.association - 1];
            if (body.obsolete || !candidates[body.association - 1].position) {
                inspect(VisibilityCause::hiddenParent);
                continue;
            }
            entry.association = body.association;
        } else if (entry.visibility.parent && !isPointSymbol(entry.kind)) {
            const auto parent = parentOf(entry, entry.visibility.parent);
            const auto owner = parent ? ownerOf(*parent) : std::nullopt;
            if (owner && candidates[*owner].position) {
                entry.association = *owner + 1;
                entry.standsIn |= candidates[*owner].standsIn;
            } else if ((entry.figure || !entry.visibility.mandatory) && (owner || !offscreenController(entry))) {
                inspect(VisibilityCause::hiddenParent);
                continue;
            }
        }
        if (entry.visibility.dependentGeometry || entry.kind == LayoutKind::geometry) {
            if (entry.pixels.intersects(screen)) entry.position = Point{};
            continue;
        }
        if (!entry.pixels.intersects(screen)) {
            // An otherwise eligible light just outside the screen can still
            // own an on-screen sector. Its glyph reserves no screen space.
            if (isPointSymbol(entry.kind)) entry.position = Point{};
            continue;
        }
        if (entry.kind == LayoutKind::sounding && !entry.visibility.mandatory &&
            !soundingGrid_.selected(entry.anchor, i)) {
            ++visibilityReport_.soundingDensityRejected;
            inspect(VisibilityCause::soundingDensity);
            continue;
        }
        // Retain alternate anchors for panning and for blocked first choices.
        const bool routeName = entry.kind == LayoutKind::name && entry.visibility.feature != 0 &&
            entry.visibility.category == VisibilityClass::routing && !entry.visibility.mandatory;
        if (routeName && placedRouteNames.contains(entry.visibility.feature)) {
            ++visibilityReport_.collidingAnnotations;
            inspect(VisibilityCause::collision);
            continue;
        }
        auto placementBounds = entry.pixels;
        // OSM waterways can have a distinct name at every junction. Leave
        // more space around names on regional views, across cell boundaries.
        // Only the collision box grows. Symbols and linework stay independent.
        if (entry.kind == LayoutKind::name && !entry.visibility.mandatory && settings.mode != DeclutterMode::full &&
            isCommunityChart(active_[entry.chartIndex]->chart->id())) {
            const double gap = std::clamp(groundMpp / 12., 1., 12.);
            placementBounds = {placementBounds.west - gap, placementBounds.south - gap * 0.5,
                               placementBounds.east + gap, placementBounds.north + gap * 0.5};
        }
        // Hazards need real contact to collide, so they get no extra spacing.
        if (!entry.visibility.mandatory && isPointSymbol(entry.kind) && !isHazard(entry) &&
            entry.detail != SymbolAtlas::PointDetail::none) {
            // The collision index spans charts, so a seam never doubles the
            // peak density. Rejected markers also suppress their captions.
            const auto gap = entry.detail == SymbolAtlas::PointDetail::elevation
                ? 8.0 + 15.0 * hazardGeneralization : 6.0 * hazardGeneralization;
            placementBounds = {placementBounds.west - gap, placementBounds.south - gap,
                               placementBounds.east + gap, placementBounds.north + gap};
        }
        const bool aid = isPointSymbol(entry.kind) &&
            (entry.carriesAid || isNavigationAid(entry.visibility.category));
        // A depth without its own hazard body competes like any other text.
        const auto role = isHazard(entry) ? LayoutRole::hazard : aid ? LayoutRole::navigationAid :
            entry.hazardDepth && entry.association != i + 1 ? LayoutRole::hazardDepth : LayoutRole::annotation;
        const bool required = requiredAnnotation(entry) || (aid && showsEveryAid(groundMpp, settings.mode));
        entry.position = screenLayout_.place(placementBounds, entry.movable, required, entry.association,
                                             isPointSymbol(entry.kind), role, entry.rank);
        if (routeName && entry.position) placedRouteNames.insert(entry.visibility.feature);
        if (!entry.position) {
            ++visibilityReport_.collidingAnnotations;
            inspect(VisibilityCause::collision);
        } else if (entry.glyphScale < entry.fullScale) {
            if (entry.detail == SymbolAtlas::PointDetail::shoreline) ++visibilityReport_.compactedShorelinePoints;
            else ++visibilityReport_.compactedHazards;
        }
    }
    sizeLightFigures(footprint, screen);
    if (reordered) std::ranges::sort(draws, {}, &AnnotationDraw::sequence);
    const auto accepted = [&](const AnnotationDraw& item) {
        if (item.annotation == noAnnotation) return false;
        const auto& entry = candidates[item.annotation];
        return entry.position && entry.pixels.intersects(screen);
    };
    for (auto& item : draws) {
        if (item.annotation == noAnnotation) continue;
        const auto& entry = candidates[item.annotation];
        item.draw.lightFigure = entry.figure;
        item.draw.chartText = !entry.hazardDepth && (entry.kind == LayoutKind::navigationText ||
            entry.kind == LayoutKind::name || entry.kind == LayoutKind::berthName || entry.kind == LayoutKind::text);
        if (!(entry.standsIn || entry.figure)) continue;
        // The finer chart's fills would hide the ring and sectors of this light.
        item.draw.aboveCoverage = true;
        item.paintBefore = noAnnotation;
    }
    if (chartGeometry) {
        // Merge accepted world geometry back into the chart traversal. Higher
        // coverage fills still mask lower rays and sectors they cross.
        const std::span background(visible_);
        std::size_t first = 0;
        const auto appendBackground = [&](std::size_t end) {
            const auto batch = background.subspan(first, end - first);
            paint.insert(paint.end(), batch.begin(), batch.end());
            first = end;
        };
        for (const auto& item : draws) {
            if (item.paintBefore == noAnnotation || !accepted(item)) continue;
            appendBackground(item.paintBefore);
            paint.push_back(item.draw);
        }
        if (!paint.empty()) {
            appendBackground(background.size());
            visible_.swap(paint);
        }
    }
    std::set<std::pair<double, double>> mooredAnchors;
    const auto paintAnnotation = [&](const AnnotationDraw& item, const ScreenAnnotation& entry) {
        if (item.paintBefore == noAnnotation) {
            auto draw = item.draw;
            draw.layoutOffset = *entry.position;
            draw.glyphScale = entry.glyphScale;
            // A buoy body, its topmark and light share one anchor. Moor it once.
            if (entry.moored && mooredAnchors.emplace(entry.anchor.x, entry.anchor.y).second) {
                reliefMoorings_.push_back({entry.anchor, *entry.position, visible_.size()});
            }
            visible_.push_back(draw);
        }
        ++visibilityReport_.renderedAnnotations;
        visibilityReport_.mandatoryAnnotations += entry.visibility.mandatory;
        if (visibleHistory_.size() < maxOptionalAnnotations && entry.visibility.feature) {
            visibleHistory_.insert(entry.stable);
        }
    };
    // No other symbol may cover the ring of a light.
    for (const bool figures : {false, true}) {
        for (const auto& item : draws) {
            if (!accepted(item)) continue;
            const auto& entry = candidates[item.annotation];
            if (entry.figure == figures) paintAnnotation(item, entry);
        }
    }
    recentlyVisible_.swap(visibleHistory_);
    if (options_.profile) {
        visibilityReport_.annotationLayoutMilliseconds = millis(Clock::now() - start);
        profile_.annotationLayout += visibilityReport_.annotationLayoutMilliseconds;
    }
}

} // namespace chart
