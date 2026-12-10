/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/geographic_coverage.hpp"
#include "enc/feature_model.hpp"

#include <ogrsf_frmts.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace chart {
namespace {

bool makeRing(OGRLinearRing& ring, std::span<const Point> points, Bounds& envelope) {
    for (const auto [x, y] : points) {
        if (!std::isfinite(x) || !std::isfinite(y) || std::abs(y) > 90) return false;
        const auto count = ring.getNumPoints();
        const auto previous = count ? ring.getX(count - 1) : x;
        const auto longitude = count ? previous + std::remainder(x - previous, 360.0) : x;
        if (count && longitude == previous && y == ring.getY(count - 1)) continue;
        ring.addPoint(longitude, y);
        envelope.include({longitude, y});
    }
    ring.closeRings();
    return ring.getNumPoints() >= 4 && envelope.east > envelope.west && envelope.north > envelope.south;
}

void shiftRing(OGRLinearRing& ring, double shift) {
    for (int i = 0; i < ring.getNumPoints(); ++i) ring.setPoint(i, ring.getX(i) + shift, ring.getY(i));
}

std::vector<Point> ringPoints(const OGRLinearRing& ring) {
    std::vector<Point> points;
    points.reserve(ring.getNumPoints());
    for (int i = 0; i < ring.getNumPoints(); ++i) points.push_back({ring.getX(i), ring.getY(i)});
    return points;
}

void appendPolygons(const OGRGeometry& shape, bool exclusion, std::vector<CoveragePolygon>& result) {
    switch (wkbFlatten(shape.getGeometryType())) {
    case wkbPolygon: {
        const auto& polygon = *shape.toPolygon();
        if (!polygon.getExteriorRing()) return;
        auto exterior = ringPoints(*polygon.getExteriorRing());
        std::vector<std::vector<Point>> holes;
        holes.reserve(polygon.getNumInteriorRings());
        for (int i = 0; i < polygon.getNumInteriorRings(); ++i) holes.push_back(ringPoints(*polygon.getInteriorRing(i)));
        auto footprint = geographicPolygon(exterior, holes, exclusion);
        if (!footprint.wkb.empty()) result.push_back(std::move(footprint));
        break;
    }
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *shape.toGeometryCollection()) appendPolygons(*part, exclusion, result);
        break;
    default:
        break;
    }
}

} // namespace

CoveragePolygon geographicPolygon(std::span<const Point> exterior, std::span<const std::vector<Point>> holes,
                                   bool exclusion) {
    OGRPolygon polygon;
    auto ring = std::make_unique<OGRLinearRing>();
    Bounds envelope;
    if (!makeRing(*ring, exterior, envelope) || envelope.east - envelope.west > 360) return {};
    const auto centre = envelope.center().x;
    const auto shift = std::remainder(centre, 360.0) - centre;
    shiftRing(*ring, shift);
    polygon.addRingDirectly(ring.release());
    envelope.west += shift;
    envelope.east += shift;
    for (const auto& hole : holes) {
        auto interior = std::make_unique<OGRLinearRing>();
        Bounds holeBounds;
        if (!makeRing(*interior, hole, holeBounds)) return {};
        const auto copies = std::round((envelope.center().x - holeBounds.center().x) / 360.0);
        shiftRing(*interior, copies * 360.0);
        polygon.addRingDirectly(interior.release());
    }
    CoveragePolygon result{envelope, std::vector<std::uint8_t>(polygon.WkbSize()), exclusion};
    if (static_cast<const OGRGeometry&>(polygon).exportToWkb(wkbNDR, result.wkb.data()) != OGRERR_NONE) return {};
    return result;
}

std::vector<CoveragePolygon> datasetCoverage(const ChartRecordSource& dataset) {
    std::vector<CoveragePolygon> result;
    dataset.replay([&](const ChartFeature& record) {
        if (record.kind != RecordKind::feature || record.geometry.empty()) return;
        bool exclusion = false;
        if (dataset.metadata.standard == EncStandard::s57 && record.sourceType == "M_COVR") {
            const auto* encoded = featureAttribute(record.sourceAttributes, "CATCOV");
            const auto category = encoded ? attributeText(*encoded) : "1";
            if (category != "1" && category != "2") return;
            exclusion = category == "2";
        } else if (dataset.metadata.standard != EncStandard::s101 || record.type != "DataCoverage") {
            return;
        }
        OGRGeometry* decoded{};
        if (OGRGeometryFactory::createFromWkb(record.geometry.data(), nullptr, &decoded,
                                             record.geometry.size(), wkbVariantIso) != OGRERR_NONE) return;
        const std::unique_ptr<OGRGeometry> geometry(decoded);
        appendPolygons(*geometry, exclusion, result);
    });
    return result;
}

} // namespace chart
