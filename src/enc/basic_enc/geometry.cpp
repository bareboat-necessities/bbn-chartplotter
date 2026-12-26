/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

namespace basic_enc_detail {

void MeshBuilder::append(Tile& tile, Point world, Point offset, Color color) {
    tile.bounds.include(world);
    tile.vertices.push_back({static_cast<float>(world.x - tile.origin.x),
                             static_cast<float>(world.y - tile.origin.y),
                             static_cast<float>(offset.x), static_cast<float>(offset.y), color});
}

void MeshBuilder::quad(Tile& tile, Point start, Point end, Point a, Point b, Point c, Point d, Color color) {
    append(tile, start, a, color);
    append(tile, start, b, color);
    append(tile, end, c, color);
    append(tile, start, b, color);
    append(tile, end, d, color);
    append(tile, end, c, color);
}

void MeshBuilder::stroke(Point start, Point end, Pass pass, double cutoff, float width, Color color) {
    const double dx = end.x - start.x;
    const double dy = end.y - start.y;
    const double length = std::hypot(dx, dy);
    if (length < 1e-6) {
        return;
    }
    const int parts = static_cast<int>(std::ceil(length / (2 * tileSize_)));
    const double alongX = dx * width * 0.5 / length;
    const double alongY = dy * width * 0.5 / length;
    const Point a{-alongY - alongX, alongX - alongY};
    const Point b{alongY - alongX, -alongX - alongY};
    const Point c{-alongY + alongX, alongX + alongY};
    const Point d{alongY + alongX, -alongX + alongY};
    Point left = start;
    for (int index = 1; index <= parts; ++index) {
        const Point right{start.x + dx * index / parts, start.y + dy * index / parts};
        auto& tile = tileFor(pass, cutoff, {(left.x + right.x) * 0.5, (left.y + right.y) * 0.5},
                             ChartLayer::contours);
        quad(tile, left, right, a, b, c, d, color);
        left = right;
    }
}

std::span<const double> MeshBuilder::dashPattern(LinePattern pattern) {
    static constexpr std::array dashed{5.0, 3.8};
    static constexpr std::array dotted{1.0, 3.5};
    static constexpr std::array dashDot{5.4, 3.0, 1.0, 3.0};
    switch (pattern) {
    case LinePattern::dashed: return dashed;
    case LinePattern::dotted: return dotted;
    case LinePattern::dashDot: return dashDot;
    case LinePattern::solid: return {};
    }
    return {};
}

void MeshBuilder::patternedLine(const OGRLineString& ring, const Style& style, double cutoff,
                   std::span<const double> pattern) {
    struct Segment {
        Point start;
        Point end;
        double length;
    };
    constexpr double minimumLength = 1e-6;
    std::vector<Segment> segments;
    segments.reserve(static_cast<std::size_t>(ring.getNumPoints()));
    double total = 0;
    std::optional<Point> previous;
    for (int index = 0; index < ring.getNumPoints(); ++index) {
        const auto point = project(ring.getX(index), ring.getY(index));
        if (previous && point) {
            const double length = std::hypot(point->x - previous->x, point->y - previous->y);
            if (length > minimumLength) {
                segments.push_back({*previous, *point, length});
                total += length;
            }
        }
        previous = point;
    }
    if (segments.empty()) {
        return;
    }

    // Convert the pattern at the cell's native scale. Long regulatory
    // boundaries can span hundreds of miles, so cap the number of repeats.
    constexpr double maxRepeats = 256;
    const auto repeat = std::accumulate(pattern.begin(), pattern.end(), 0.0);
    const double scale = std::max(nativePixel_, total / (maxRepeats * repeat));
    std::size_t index = 0;
    double remaining = pattern[index] * scale;
    for (const auto& segment : segments) {
        const auto at = [&](double distance) {
            const double fraction = distance / segment.length;
            return Point{std::lerp(segment.start.x, segment.end.x, fraction),
                         std::lerp(segment.start.y, segment.end.y, fraction)};
        };
        for (double distance = 0; distance + minimumLength < segment.length;) {
            const double step = std::min(remaining, segment.length - distance);
            if (index % 2 == 0 && step > minimumLength) {
                stroke(at(distance), at(distance + step), style.pass, cutoff, style.width, style.edge);
            }
            distance += step;
            remaining -= step;
            if (remaining <= minimumLength) {
                index = (index + 1) % pattern.size();
                remaining = pattern[index] * scale;
            }
        }
    }
}

void MeshBuilder::line(const OGRLineString& ring, const Style& style, double cutoff) {
    if (const auto pattern = dashPattern(style.pattern); !pattern.empty()) {
        patternedLine(ring, style, cutoff, pattern);
        return;
    }
    std::optional<Point> previous;
    for (int index = 0; index < ring.getNumPoints(); ++index) {
        const auto point = project(ring.getX(index), ring.getY(index));
        if (previous && point) {
            stroke(*previous, *point, style.pass, cutoff, style.width, style.edge);
        }
        previous = point;
    }
}

bool MeshBuilder::projectRing(OGRPolygon& polygon, const OGRLinearRing& ring) const {
    if (ring.getNumPoints() < 4) {
        return false;
    }
    OGRLinearRing projected;
    for (int index = 0; index < ring.getNumPoints(); ++index) {
        const auto point = project(ring.getX(index), ring.getY(index));
        if (!point) {
            return false;
        }
        projected.addPoint(point->x, point->y);
    }
    projected.closeRings();
    return polygon.addRing(&projected) == OGRERR_NONE;
}

auto MeshBuilder::projectPolygon(const OGRPolygon& source) const -> Shape {
    OGRPolygon polygon;
    if (!source.getExteriorRing() || !projectRing(polygon, *source.getExteriorRing())) {
        return shape(nullptr);
    }
    for (int index = 0; index < source.getNumInteriorRings(); ++index) {
        if (!projectRing(polygon, *source.getInteriorRing(index))) {
            return shape(nullptr);
        }
    }
    return shape(polygon.exportToGEOS(geos_.handle));
}

void MeshBuilder::gatherCoverage(const OGRGeometry& geometry, double category) {
    if (wkbFlatten(geometry.getGeometryType()) == wkbMultiPolygon ||
        wkbFlatten(geometry.getGeometryType()) == wkbGeometryCollection) {
        for (const auto* part : *geometry.toGeometryCollection()) {
            gatherCoverage(*part, category);
        }
        return;
    }
    if (wkbFlatten(geometry.getGeometryType()) != wkbPolygon || (category != 1 && category != 2)) {
        return;
    }
    auto area = projectPolygon(*geometry.toPolygon());
    if (area && GEOSisValid_r(geos_.handle, area.get()) != 1) {
        area = shape(GEOSMakeValid_r(geos_.handle, area.get()));
    }
    if (!area) {
        throw std::runtime_error("Cannot read an S-57 coverage polygon");
    }
    if (coverageSpool_) {
        coverageSpool_->add(category == 1, geos_.handle, area.get());
        return;
    }
    auto& combined = category == 1 ? coverage_ : excluded_;
    if (combined) {
        area = shape(GEOSUnion_r(geos_.handle, combined.get(), area.get()));
        if (!area) {
            throw std::runtime_error("Cannot combine S-57 coverage polygons");
        }
    }
    combined = std::move(area);
}

void MeshBuilder::fill(const GEOSGeometry* area, Pass pass, Color color, double cutoff, bool repair) {
    if (!area) {
        ++failedPolygons_;
        return;
    }
    const auto ctx = geos_.handle;
    const auto type = GEOSGeomTypeId_r(ctx, area);
    if (type == GEOS_MULTIPOLYGON || type == GEOS_GEOMETRYCOLLECTION) {
        for (int index = 0, count = GEOSGetNumGeometries_r(ctx, area); index < count; ++index) {
            fill(GEOSGetGeometryN_r(ctx, area, index), pass, color, cutoff, repair);
        }
    } else if (type == GEOS_POLYGON) {
        auto triangles = shape(GEOSConstrainedDelaunayTriangulation_r(ctx, area));
        if (triangles) {
            addTriangles(triangles.get(), pass, color, cutoff);
        } else if (repair) {
            auto valid = shape(GEOSMakeValid_r(ctx, area));
            fill(valid.get(), pass, color, cutoff, false);
        } else {
            ++failedPolygons_;
        }
    }
}

void MeshBuilder::addTriangles(const GEOSGeometry* geometry, Pass pass, Color color, double cutoff) {
    const auto ctx = geos_.handle;
    const auto type = GEOSGeomTypeId_r(ctx, geometry);
    if (type == GEOS_POLYGON) {
        const auto* ring = GEOSGetExteriorRing_r(ctx, geometry);
        const auto* coordinates = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
        unsigned int length{};
        if (!coordinates || !GEOSCoordSeq_getSize_r(ctx, coordinates, &length) || length != 4) {
            return;
        }
        std::array<Point, 3> corners{};
        Point center;
        for (unsigned int index = 0; index < corners.size(); ++index) {
            auto& point = corners[index];
            if (!GEOSCoordSeq_getXY_r(ctx, coordinates, index, &point.x, &point.y)) {
                return;
            }
            center.x += point.x / 3;
            center.y += point.y / 3;
        }
        auto& tile = tileFor(pass, cutoff, center, pass == Pass::coverage ? ChartLayer::coverage : ChartLayer::areas);
        const auto first = static_cast<std::uint32_t>(tile.vertices.size());
        for (const auto point : corners) {
            append(tile, point, {}, color);
        }
        tile.markRelief(ReliefKind::area, first);
    } else if (type == GEOS_MULTIPOLYGON || type == GEOS_GEOMETRYCOLLECTION) {
        for (int index = 0, count = GEOSGetNumGeometries_r(ctx, geometry); index < count; ++index) {
            if (index % 1024 == 0) {
                checkStop(stop_);
            }
            addTriangles(GEOSGetGeometryN_r(ctx, geometry, index), pass, color, cutoff);
        }
    }
}

void MeshBuilder::drawDepthContourLabel(const OGRLineString& line, const OGRFeature& feature) {
    const auto contour = number(feature, "VALDCO");
    if (!contour || line.getNumPoints() < 10 || *contour <= 0 ||
        (std::fmod(*contour, 5.0) != 0 && *contour != 2)) {
        return;
    }
    const int middle = line.getNumPoints() / 2;
    const auto a = project(line.getX(middle - 4), line.getY(middle - 4));
    const auto b = project(line.getX(middle + 4), line.getY(middle + 4));
    const auto point = project(line.getX(middle), line.getY(middle));
    if (point && a && b && std::hypot(a->x - b->x, a->y - b->y) > 17 * nativePixel_) {
        const auto scamin = sourceScale(feature);
        const VisibilityMetadata visibility{.feature = featureIdentity_, .sourceScale = scamin,
            .category = VisibilityClass::annotation, .source = scamin ? ScaleSource::s57 : ScaleSource::none};
        drawDepthLabel(Pass::labels, limit(feature, 1.8), *point, *contour, 3, visibility);
    }
}

void MeshBuilder::drawArea(const OGRPolygon& polygon, const OGRFeature& feature, const Style& style, double cutoff) {
    auto area = style.fill || style.mark != Mark::none ? projectPolygon(polygon) : shape(nullptr);
    if (style.fill) {
        // The water of a danger covers the depths around it, but no contour or route.
        fill(area.get(), style.pass == Pass::hazards ? Pass::dredged : style.pass, style.fill, cutoff);
    }
    if (style.edge) {
        if (const auto* exterior = polygon.getExteriorRing()) {
            line(*exterior, style, cutoff);
        }
        for (int index = 0; index < polygon.getNumInteriorRings(); ++index) {
            line(*polygon.getInteriorRing(index), style, cutoff);
        }
    }
    const auto flow = flowFor(feature.GetDefnRef()->GetName(), feature);
    if (flow && !area) area = projectPolygon(polygon);
    if (area && (flow || style.mark != Mark::none)) {
        auto location = shape(GEOSPointOnSurface_r(geos_.handle, area.get()));
        Point point;
        if (location && GEOSGeomGetX_r(geos_.handle, location.get(), &point.x) &&
            GEOSGeomGetY_r(geos_.handle, location.get(), &point.y)) {
            double extent{};
            if (flow && GEOSArea_r(geos_.handle, area.get(), &extent)) {
                drawFlow(point, *flow, std::min(80 * nativePixel_, 0.5 * std::sqrt(extent)), style, cutoff);
            }
            drawMark(point, style.mark, feature);
            if (style.mark == Mark::sign) repeatSigns(area.get(), point, feature);
        }
    }
}

void MeshBuilder::repeatSigns(const GEOSGeometry* area, Point first, const OGRFeature& feature) {
    const auto ctx = geos_.handle;
    Bounds box;
    if (!GEOSGeom_getXMin_r(ctx, area, &box.west) || !GEOSGeom_getXMax_r(ctx, area, &box.east) ||
        !GEOSGeom_getYMin_r(ctx, area, &box.south) || !GEOSGeom_getYMax_r(ctx, area, &box.north)) return;
    constexpr double maximumSigns = 256;
    const double width = box.east - box.west, height = box.north - box.south;
    const double spacing = std::max({400 * nativePixel_, std::sqrt(width * height / maximumSigns),
                                     std::max(width, height) / maximumSigns});
    if (std::max(width, height) < 1.5 * spacing) return;
    const auto release = [ctx](const GEOSPreparedGeometry* shape) { GEOSPreparedGeom_destroy_r(ctx, shape); };
    const std::unique_ptr<const GEOSPreparedGeometry, decltype(release)> prepared(GEOSPrepare_r(ctx, area), release);
    if (!prepared) return;
    const auto steps = [&](double distance) { return static_cast<int>(std::floor(distance / spacing)); };
    for (int row = -steps(first.y - box.south); row <= steps(box.north - first.y); ++row) {
        checkStop(stop_);
        for (int column = -steps(first.x - box.west); column <= steps(box.east - first.x); ++column) {
            if (row == 0 && column == 0) continue;
            const Point point{first.x + column * spacing, first.y + row * spacing};
            const auto place = shape(GEOSGeom_createPointFromXY_r(ctx, point.x, point.y));
            if (place && GEOSPreparedContains_r(ctx, prepared.get(), place.get()) == 1) drawMark(point, Mark::sign, feature);
        }
    }
}

void MeshBuilder::drawFlow(Point center, const Flow& flow, double length, const Style& style, double cutoff) {
    const auto shaft = polar(flow.bearing, length / 2);
    const auto head = [&](double direction) {
        const Point tip{center.x + shaft.x * direction, center.y + shaft.y * direction};
        const double backward = flow.bearing + (direction > 0 ? 180 : 0);
        for (const double turn : {-28., 28.}) {
            stroke(tip, polar(backward + turn, length / 4, tip), style.pass, cutoff, 1.8F, style.edge);
        }
    };
    stroke({center.x - shaft.x, center.y - shaft.y}, {center.x + shaft.x, center.y + shaft.y}, style.pass, cutoff,
           1.8F, style.edge);
    head(1);
    if (flow.twoWay) head(-1);
}

void MeshBuilder::readGeometry(const OGRGeometry& geometry, std::string_view name,
                  const OGRFeature& feature, const Style& style) {
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint: {
        const auto& ogrPoint = *geometry.toPoint();
        const auto point = project(ogrPoint.getX(), ogrPoint.getY());
        if (point && name == "SOUNDG") {
            addSounding(ogrPoint, *point, feature);
        } else if (point && style.mark != Mark::none) {
            drawMark(*point, style.mark, feature);
        }
        if (const auto flow = point ? flowFor(name, feature) : std::nullopt) {
            drawFlow(*point, *flow, 40 * nativePixel_, style, limit(feature, 2));
        }
        break;
    }
    case wkbLineString: {
        const auto& path = *geometry.toLineString();
        if (style.edge) {
            line(path, style, geometryLimit(name, feature, style));
        }
        if (name == "DEPCNT") {
            drawDepthContourLabel(path, feature);
        } else if (style.mark != Mark::none && path.getNumPoints() > 0) {
            const int middle = path.getNumPoints() / 2;
            if (const auto point = project(path.getX(middle), path.getY(middle))) {
                drawMark(*point, style.mark, feature);
            }
        }
        break;
    }
    case wkbPolygon:
        if (name == "SWPARE") {
            // The depth to which the area is clear. It is a label, as nobody sounded it at this point.
            const auto depth = number(feature, "DRVAL1");
            const auto point = depth ? labelAnchor(geometry) : std::nullopt;
            if (point) {
                const auto scamin = sourceScale(feature);
                const VisibilityMetadata visibility{.feature = featureIdentity_, .sourceScale = scamin,
                    .category = VisibilityClass::annotation, .source = scamin ? ScaleSource::s57 : ScaleSource::none};
                drawDepthLabel(Pass::labels, limit(feature, 6), *point, *depth, -4.5, visibility, true);
            }
        }
        drawArea(*geometry.toPolygon(), feature, style, geometryLimit(name, feature, style));
        break;
    case wkbMultiLineString:
    case wkbMultiPoint:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) {
            readGeometry(*part, name, feature, style);
        }
        break;
    default:
        break;
    }
}

} // namespace basic_enc_detail

} // namespace chart
