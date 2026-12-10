/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/selection_inspector.hpp"

#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "charts/supporting_text.hpp"
#include "scheduler/resource_manager.hpp"
#endif

#include <algorithm>
#include <iostream>
#include <limits>
#include <sstream>
#include <streambuf>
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

bool SelectionInspector::track(Renderer& renderer, Point logical) {
    auto selected = renderer.pick(logical, tolerance_);
    const bool same = std::ranges::equal(selection_.overlays, selected.overlays, {}, &OverlayHit::id, &OverlayHit::id) &&
        std::ranges::equal(selection_.chartFeatures, selected.chartFeatures, [](const auto& a, const auto& b) {
            return a.generation == b.generation && a.ordinal == b.ordinal && a.sounding == b.sounding;
        }) && selection_.rasterCoversChart == selected.rasterCoversChart && selection_.truncated == selected.truncated;
    const bool locationChanged = selection_.chartPlane != selected.chartPlane;
    selection_ = std::move(selected);
    previousPosition_ = logical;
    terrainSelected_ = false;
    if (!same) index_ = 0;
    if (same && (count() || !locationChanged)) return false;
    describe(renderer, false);
    return true;
}

void SelectionInspector::inspect(Renderer& renderer) { describe(renderer); }

void SelectionInspector::clear(Renderer& renderer) {
    selection_ = {};
    previousPosition_.reset();
    index_ = 0;
    label_.clear();
    std::string{}.swap(details_);
    detailsCharge_ = {};
    renderer.applyOverlayBatch({{}, {highlightId}});
}

void SelectionInspector::next(Renderer& renderer, bool full) {
    const auto count = selection_.overlays.size() + selection_.chartFeatures.size();
    if (terrainSelected_ || !count) return;
    index_ = (index_ + 1) % count;
    describe(renderer, full);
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

void SelectionInspector::describe(Renderer& renderer, bool full) {
    constexpr std::size_t detailLimit = 128 * 1024;
    renderer.applyOverlayBatch({{}, {highlightId}});
    label_.clear();
    std::string{}.swap(details_);
    detailsCharge_ = {};
    if (full && resources_) {
        auto charge = resources_->tryReserve(ResourceKind::overlayGeometry, detailLimit, Priority::visibleChart);
        if (!charge) {
            label_ = "ENC inspection deferred by memory budget";
            std::cout << label_ << std::endl;
            return;
        }
        detailsCharge_ = std::move(*charge);
    }
    if (full) details_.reserve(detailLimit);
    struct BoundedBuffer : std::streambuf {
        std::string& text;
        const std::size_t limit;
        bool truncated{};
        BoundedBuffer(std::string& text, std::size_t limit) : text(text), limit(limit) {}
        std::streamsize xsputn(const char* data, std::streamsize count) override {
            const auto available = std::min<std::size_t>(static_cast<std::size_t>(count), limit - text.size());
            text.append(data, available);
            truncated |= available != static_cast<std::size_t>(count);
            return count;
        }
        int overflow(int c) override {
            if (c != traits_type::eof()) {
                const char value = static_cast<char>(c);
                xsputn(&value, 1);
            }
            return traits_type::not_eof(c);
        }
    } buffer(details_, full ? detailLimit - 80 : 0);
    std::ostream output(&buffer);
    struct Publish {
        std::string& text;
        bool full;
        bool& truncated;
        ~Publish() {
            if (!full) return;
            if (truncated) {
                if (!text.empty()) {
                    auto start = text.size() - 1;
                    while (start && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80) --start;
                    const auto lead = static_cast<unsigned char>(text[start]);
                    const std::size_t length = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
                    if (text.size() - start < length) text.resize(start);
                }
                text += "\n[Inspection text limit reached; query the source record for more.]\n";
            }
            std::cout << text << std::flush;
        }
    } publish{details_, full, buffer.truncated};
    if (!selection_.chartPlane) return;
    if (terrainSelected_) {
        if (!selection_.terrain) {
            label_ = "Terrain surface unavailable at cursor";
            output << label_ << std::endl;
            return;
        }
        const auto& hit = *selection_.terrain;
        label_ = "Terrain surface " + location(hit.geo);
        output << label_ << "\n  Supplemental elevation = ";
        if (hit.physicalElevationMetres) output << *hit.physicalElevationMetres << " m (positive up)";
        else output << "unknown";
        output << "\n  Vertical datum = " << known(hit.verticalDatum) << std::endl;
        highlight(renderer, OverlayPoint{hit.geo}, OverlayDepth::terrain);
        return;
    }
    const auto count = selection_.overlays.size() + selection_.chartFeatures.size();
    if (!count) {
        label_ = "Chart plane " + location(*selection_.chartPlane);
        if (selection_.rasterCoversChart) label_ += " | NOAA raster covering ENC objects";
        if (selection_.truncated) label_ += " | ENC pick incomplete";
        output << label_ << std::endl;
        return;
    }
    const auto position = " (" + std::to_string(index_ + 1) + '/' + std::to_string(count) +
        (selection_.truncated ? "+)" : ")");
    if (index_ < selection_.overlays.size()) {
        const auto& hit = selection_.overlays[index_];
        label_ = "Overlay " + std::to_string(hit.id) + position;
        output << label_ << std::endl;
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
            output << label_ << std::endl;
            return;
        }
        const auto& chart = metadata->metadata;
        const auto name = recordName(*feature);
        label_ = known(feature->type.empty() ? feature->sourceType : feature->type);
        if (!name.empty()) label_ += " " + known(name);
        label_ += position;
        if (!full) return;
        output << label_ << "\n  Chart = " << known(chart.cell) << " | Producer = " << known(chart.producer)
                  << "\n  Edition = " << known(chart.edition) << " | Update = " << known(chart.update)
                  << "\n  Depth datum = " << known(chart.depthDatum) << " | Units = " << known(chart.depthUnits)
                  << "\n  Elevation datum = " << known(chart.elevationDatum) << " | Units = " << known(chart.elevationUnits)
                  << '\n';
        if (hit.sounding) {
            const auto& sounding = *hit.sounding;
            output << "  Sounding position = " << location(sounding.position) << "\n  Encoded sounding = ";
            if (sounding.encodedDepth) output << *sounding.encodedDepth << ' ' << known(chart.depthUnits);
            else output << "unknown";
            output << '\n';
        }
        if (!hasQuality(feature->attributes) && !hasQuality(feature->sourceAttributes)) {
            output << "  Feature quality = unknown from direct attributes. See associated records.\n";
        }
        std::size_t remainingBytes = 64 * 1024;
        std::size_t remainingDocuments = 8;
        const auto supportingText = [&](const ChartFeature& record) {
            if (!hasSupportingTextReferences(record) || buffer.truncated) return;
            if (!remainingBytes || !remainingDocuments) {
                output << "  [Additional supporting text omitted at the inspection limit]\n";
                return;
            }
            const auto documents = readSupportingText(*hit.generation, chart, record,
                {.maxBytes = remainingBytes, .maxDocuments = remainingDocuments, .resources = resources_});
            if (!documents.documents.empty()) output << "Supporting text documents\n";
            remainingDocuments -= std::min(remainingDocuments, documents.documents.size());
            for (const auto& document : documents.documents) {
                output << "  " << known(document.sourceAttribute) << " = " << known(document.reference)
                       << " | " << supportingTextStatusName(document.status);
                if (!document.encoding.empty()) output << " | " << known(document.encoding);
                output << '\n';
                if (!document.text.empty()) output << document.text << '\n';
                remainingBytes -= std::min(remainingBytes, document.text.size());
                if (document.truncated) output << "  [Document text truncated at the configured byte limit]\n";
            }
            if (documents.referenceLimit) output << "  [Additional document references omitted at the configured limit]\n";
        };
        supportingText(*feature);
        output << "Source provenance\n  Source = " << known(version.source) << " | Member = " << known(version.member)
               << "\n  Fingerprint = " << known(version.fingerprint)
               << "\n  Horizontal CRS = " << known(chart.horizontalCrs)
               << "\n  Source record = " << known(feature->sourceType) << ' ' << known(feature->sourceId)
               << "\n  Conversion = " << known(feature->conversion) << '\n';
        attributes(output, "Normalized attributes", feature->attributes);
        attributes(output, "Source attributes", feature->sourceAttributes);
        attributes(output, "Dataset attributes", chart.sourceAttributes);
        output << "Associated records\n";
        const auto links = store.resolveLinks(version, hit.ordinal);
        if (links) {
            for (const auto& link : *links) {
                const auto& association = link.link;
                output << "  " << known(association.association) << " | Role = " << known(association.role)
                          << " | Source record = " << known(association.targetLayer) << ' ' << known(association.targetId);
                if (link.resolution == LinkResolution::ambiguous) output << " (ambiguous)";
                if (link.resolution == LinkResolution::missing) output << " (missing)";
                output << '\n';
                if (!link.target) continue;
                if (const auto target = store.record(version, *link.target)) {
                    output << "  " << known(target->type.empty() ? target->sourceType : target->type) << '\n';
                    supportingText(*target);
                    attributes(output, "  Normalized attributes", target->attributes);
                    attributes(output, "  Source attributes", target->sourceAttributes);
                }
            }
        } else {
            output << "  Associated records unavailable\n";
        }
        output << std::flush;
        if (hit.sounding) highlight(renderer, OverlayPoint{hit.sounding->position});
        else if (!feature->geometry.empty()) highlight(renderer, OverlayHighlight{std::move(feature->geometry)});
    } catch (const ResourcePressure&) {
        label_ = "ENC inspection deferred by memory budget";
        output << label_ << std::endl;
    } catch (const std::exception& error) {
        label_ = "ENC inspection failed";
        std::clog << label_ << " | " << known(error.what()) << '\n';
    }
#endif
}

} // namespace chart
