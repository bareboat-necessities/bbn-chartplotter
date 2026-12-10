/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/selection_inspector.hpp"

#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "scheduler/resource_manager.hpp"
#endif

#include <algorithm>
#include <iostream>
#include <limits>
#include <sstream>
#include <utility>

namespace chart {
namespace {

constexpr auto highlightId = std::numeric_limits<OverlayId>::max();

std::string known(std::string_view value) {
    if (value.empty()) return "unknown";
    std::string printable(value);
    for (auto& c : printable) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    }
    return printable;
}

std::string location(GeoPoint point) {
    std::ostringstream formatted;
    formatted.precision(9);
    formatted << point.latitude << "°, " << point.longitude << "°";
    return formatted.str();
}

#ifdef BBN_HAS_FEATURE_DATABASE
void attributes(std::ostream& out, std::string_view heading, const std::vector<FeatureAttribute>& fields) {
    out << heading << '\n';
    for (const auto& field : fields) {
        out << "  " << known(field.code) << " = " << known(attributeText(field.value)) << '\n';
    }
}

bool hasQuality(const std::vector<FeatureAttribute>& fields) {
    return std::ranges::any_of(fields, [](const auto& field) {
        const std::string_view code = field.code;
        return (code.starts_with("quality") || code.starts_with("horizontalPosition") ||
                code.starts_with("verticalUncertainty") || code == "QUASOU" || code == "QUAPOS" ||
                code == "CATZOC" || code == "SOUACC" || code == "POSACC" || code == "TECSOU") &&
            !std::holds_alternative<std::monostate>(field.value);
    });
}

std::string recordName(const ChartFeature& feature) {
    if (const auto* name = featureAttribute(feature.attributes, "featureName")) return attributeText(*name);
    if (const auto* name = featureAttribute(feature.sourceAttributes, "OBJNAM")) return attributeText(*name);
    return {};
}
#endif

} // namespace

void SelectionInspector::select(Renderer& renderer, Point logical, bool terrainProbe) {
    auto selected = renderer.pick(logical, tolerance_);
    const auto count = selected.overlays.size() + selected.chartFeatures.size();
    const bool terrain = terrain_ || terrainProbe;
    const bool samePlace = previousPosition_ &&
        std::hypot(logical.x - previousPosition_->x, logical.y - previousPosition_->y) <= 5;
    const bool repeat = !terrain && !terrainSelected_ && count && samePlace &&
        std::ranges::equal(selection_.overlays, selected.overlays, {}, &OverlayHit::id, &OverlayHit::id) &&
        std::ranges::equal(selection_.chartFeatures, selected.chartFeatures, [](const auto& a, const auto& b) {
            return a.generation == b.generation && a.ordinal == b.ordinal && a.sounding == b.sounding;
        });
    index_ = repeat ? (index_ + 1) % count : 0;
    selection_ = std::move(selected);
    terrainSelected_ = terrain;
    previousPosition_ = logical;
    describe(renderer);
}

void SelectionInspector::next(Renderer& renderer) {
    const auto count = selection_.overlays.size() + selection_.chartFeatures.size();
    if (terrainSelected_ || !count) return;
    index_ = (index_ + 1) % count;
    describe(renderer);
}

void SelectionInspector::toggleTerrain(Renderer& renderer) {
    terrain_ = !terrain_;
    selection_ = {};
    previousPosition_.reset();
    label_ = terrain_ ? "Terrain picking" : "Chart-plane picking";
    renderer.applyOverlayBatch({{}, {highlightId}});
}

void SelectionInspector::highlight(Renderer& renderer, OverlayGeometry geometry, OverlayDepth placement) {
    const auto admission = renderer.applyOverlayBatch({{{highlightId, std::move(geometry),
        {color(216, 29, 143), color(216, 29, 143, 38), 3, 15},
        {.pickable = false, .zOrder = 50, .depth = placement}}}, {}});
    if (std::ranges::find(admission.rejected, highlightId) != admission.rejected.end()) {
        label_ += " | Highlight unavailable under memory pressure";
        std::cout << "Highlight unavailable under memory pressure" << std::endl;
    }
}

void SelectionInspector::describe(Renderer& renderer) {
    renderer.applyOverlayBatch({{}, {highlightId}});
    label_.clear();
    if (!selection_.chartPlane) return;
    if (terrainSelected_) {
        if (!selection_.terrain) {
            label_ = "Terrain surface unavailable at cursor";
            std::cout << label_ << std::endl;
            return;
        }
        const auto& hit = *selection_.terrain;
        label_ = "Terrain surface " + location(hit.geo);
        std::cout << label_ << "\n  Supplemental elevation = ";
        if (hit.physicalElevationMetres) std::cout << *hit.physicalElevationMetres << " m (positive up)";
        else std::cout << "unknown";
        std::cout << "\n  Vertical datum = " << known(hit.verticalDatum) << std::endl;
        highlight(renderer, OverlayPoint{hit.geo}, OverlayDepth::terrain);
        return;
    }
    const auto count = selection_.overlays.size() + selection_.chartFeatures.size();
    if (!count) {
        label_ = "Chart plane " + location(*selection_.chartPlane);
        if (selection_.rasterCoversChart) label_ += " | NOAA raster covering ENC objects";
        if (selection_.truncated) label_ += " | ENC pick incomplete";
        std::cout << label_ << std::endl;
        return;
    }
    const auto position = " (" + std::to_string(index_ + 1) + '/' + std::to_string(count) +
        (selection_.truncated ? "+)" : ")");
    if (index_ < selection_.overlays.size()) {
        const auto& hit = selection_.overlays[index_];
        label_ = "Overlay " + std::to_string(hit.id) + position;
        std::cout << label_ << std::endl;
        return;
    }
#ifdef BBN_HAS_FEATURE_DATABASE
    const auto& hit = selection_.chartFeatures[index_ - selection_.overlays.size()];
    const auto& version = hit.generation->version();
    try {
        const FeatureStore store(hit.generation->featureDatabase(), FeatureStore::Mode::readOnly,
            {.pageCacheKiB = 256, .resources = resources_});
        auto feature = store.recordAtOrdinal(version, hit.ordinal);
        const auto metadata = store.metadata(version);
        if (!feature || !metadata) {
            label_ = "Displayed ENC record unavailable";
            std::cout << label_ << std::endl;
            return;
        }
        const auto& chart = metadata->metadata;
        const auto name = recordName(*feature);
        label_ = known(feature->type.empty() ? feature->sourceType : feature->type);
        if (!name.empty()) label_ += " " + known(name);
        label_ += position;
        std::cout << label_ << "\n  Chart = " << known(chart.cell) << " | Producer = " << known(chart.producer)
                  << "\n  Source = " << known(version.source) << " | Member = " << known(version.member)
                  << "\n  Edition = " << known(chart.edition) << " | Update = " << known(chart.update)
                  << "\n  Fingerprint = " << known(version.fingerprint)
                  << "\n  Horizontal CRS = " << known(chart.horizontalCrs)
                  << "\n  Depth datum = " << known(chart.depthDatum) << " | Units = " << known(chart.depthUnits)
                  << "\n  Elevation datum = " << known(chart.elevationDatum) << " | Units = " << known(chart.elevationUnits)
                  << "\n  Source record = " << known(feature->sourceType) << ' ' << known(feature->sourceId)
                  << "\n  Conversion = " << known(feature->conversion) << '\n';
        if (hit.sounding) {
            const auto& sounding = *hit.sounding;
            std::cout << "  Sounding position = " << location(sounding.position) << "\n  Encoded sounding = ";
            if (sounding.encodedDepth) std::cout << *sounding.encodedDepth << ' ' << known(chart.depthUnits);
            else std::cout << "unknown";
            std::cout << '\n';
        }
        if (!hasQuality(feature->attributes) && !hasQuality(feature->sourceAttributes)) {
            std::cout << "  Feature quality = unknown from direct attributes. See associated records.\n";
        }
        attributes(std::cout, "Normalized attributes", feature->attributes);
        attributes(std::cout, "Source attributes", feature->sourceAttributes);
        attributes(std::cout, "Dataset attributes", chart.sourceAttributes);
        std::cout << "Associated records\n";
        const auto links = store.resolveLinks(version, {feature->kind, feature->sourceId, feature->sourceType});
        if (links) {
            for (const auto& link : *links) {
                const auto& association = link.link;
                std::cout << "  " << known(association.association) << " | Role = " << known(association.role)
                          << " | Source record = " << known(association.targetLayer) << ' ' << known(association.targetId);
                if (link.resolution == LinkResolution::ambiguous) std::cout << " (ambiguous)";
                if (link.resolution == LinkResolution::missing) std::cout << " (missing)";
                std::cout << '\n';
                if (!link.target) continue;
                if (const auto target = store.record(version, *link.target)) {
                    std::cout << "  " << known(target->type.empty() ? target->sourceType : target->type) << '\n';
                    attributes(std::cout, "  Normalized attributes", target->attributes);
                    attributes(std::cout, "  Source attributes", target->sourceAttributes);
                }
            }
        } else {
            std::cout << "  Associated records unavailable\n";
        }
        std::cout << std::flush;
        if (hit.sounding) highlight(renderer, OverlayPoint{hit.sounding->position});
        else if (!feature->geometry.empty()) highlight(renderer, OverlayHighlight{std::move(feature->geometry)});
    } catch (const ResourcePressure&) {
        label_ = "ENC inspection deferred by memory budget";
        std::cout << label_ << std::endl;
    } catch (const std::exception& error) {
        label_ = "ENC inspection failed";
        std::clog << label_ << " | " << known(error.what()) << '\n';
    }
#endif
}

} // namespace chart
