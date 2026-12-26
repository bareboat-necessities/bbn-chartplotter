/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"
#include "portrayal/chart1_instructions.hpp"

namespace chart {

namespace basic_enc_detail {

std::uint32_t MeshBuilder::sourceScale(const OGRFeature& feature) {
    const auto denominator = number(feature, "SCAMIN").value_or(0);
    return denominator > 0 && denominator <= std::numeric_limits<std::uint32_t>::max()
        ? static_cast<std::uint32_t>(denominator) : 0;
}

EncPoint MeshBuilder::markRecord(std::string_view name, const OGRFeature& feature) const {
    EncPoint point{0, 0, std::string(name), {}, {}, 0, safetyContour_};
    constexpr std::array fields{"SCAMIN", "VALNMR", "CATLIT", "CATLAM", "CATCAM", "CATSPM", "CATWRK",
                                "CATOBS", "VALSOU", "WATLEV", "QUASOU", "EXPSOU", "STATUS", "LITCHR", "CATLMK"};
    for (const auto* field : fields) {
        const int index = enc_codes::fieldIndex(feature, field);
        if (index < 0) continue;
        const auto type = feature.GetFieldDefnRef(index)->GetType();
        if (type == OFTIntegerList || type == OFTStringList) {
            std::string values;
            enc_codes::fieldCodes(feature, field, [&](int value) {
                if (!values.empty()) values += ',';
                values += std::to_string(value);
            });
            if (!values.empty()) point.attributes.emplace_back(field, std::move(values));
        } else {
            point.attributes.emplace_back(field, feature.GetFieldAsString(index));
        }
    }
    if (hasCode(feature, "GRUP", 1) || name == "LNDARE") { // A mark for land is an islet.
        point.attributes.emplace_back("PORTRAYAL_DISPLAY_BASE", "1");
        point.attributes.emplace_back("PORTRAYAL_UNBOUNDED_BASE", "1");
    }
    return point;
}

namespace {

// Objects that can hold, damage or upset a vessel, besides rocks, wrecks and obstructions.
bool otherDanger(std::string_view name) {
    static constexpr std::array<std::string_view, 9> names{"SBDARE", "WATTUR", "RAPIDS", "WATFAL", "SNDWAV", "OILBAR", "LOGPON", "FSHFAC", "MARCUL"};
    return std::ranges::find(names, name) != names.end();
}

} // namespace

VisibilityMetadata MeshBuilder::pointVisibility(std::string_view name, const OGRFeature& feature, std::uint64_t id) {
    auto point = markRecord(name, feature);
    if (otherDanger(name)) point.acronym = "OBSTRN"; // Show it as far out as other dangers.
    auto visibility = classifyPointVisibility(point, static_cast<float>(chart_.compilationScale), chart_.usageBand, inland_);
    visibility.feature = id;
    if (name == "LIGHTS" || name == "TOPMAR" || name == "DAYMAR" || name == "FOGSIG" || name == "RTPBCN") {
        const auto parent = store_.aidSupport(id);
        visibility.parent = parent.value_or(0);
        if (name == "TOPMAR" && !parent) {
            if (const auto point = associationAnchor(feature.GetGeometryRef())) {
                visibility.parent = store_.colocatedAid(*point, id);
            }
        }
        // Without a unique encoded or exactly coincident buoy, the topmark has no independent portrayal.
        if (name == "TOPMAR" && !visibility.parent) visibility.parent = std::numeric_limits<std::uint64_t>::max();
    }
    return visibility;
}

std::uint32_t MeshBuilder::nextLayoutGroup() {
    if (layoutGroup_ == std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("The S-57 cell has too many annotations for portrayal");
    }
    return ++layoutGroup_;
}

void MeshBuilder::markAnnotation(Tile& tile, std::uint32_t group, std::uint32_t first, LayoutKind kind,
                           VisibilityMetadata visibility, float rank, bool movable) {
    const auto count = static_cast<std::uint32_t>(tile.vertices.size()) - first;
    if (count != 0) tile.markLayout({group, first, count, rank, kind, movable, visibility});
}

std::optional<Point> MeshBuilder::labelAnchor(const OGRGeometry& geometry) {
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint: {
        const auto* point = geometry.toPoint();
        return project(point->getX(), point->getY());
    }
    case wkbLineString: {
        const auto* line = geometry.toLineString();
        if (line->getNumPoints() == 0) {
            return std::nullopt;
        }
        auto previous = project(line->getX(0), line->getY(0));
        auto anchor = previous;
        double longest = 0.0;
        for (int index = 1; index < line->getNumPoints(); ++index) {
            const auto next = project(line->getX(index), line->getY(index));
            if (previous && next) {
                const auto length = std::hypot(next->x - previous->x, next->y - previous->y);
                if (length > longest) {
                    anchor = Point{(next->x + previous->x) * 0.5, (next->y + previous->y) * 0.5};
                    longest = length;
                }
            }
            previous = next;
        }
        return anchor;
    }
    case wkbPolygon: {
        auto polygon = projectPolygon(*geometry.toPolygon());
        if (polygon) {
            auto center = shape(GEOSPointOnSurface_r(geos_.handle, polygon.get()));
            Point point;
            if (center && GEOSGeomGetX_r(geos_.handle, center.get(), &point.x) &&
                GEOSGeomGetY_r(geos_.handle, center.get(), &point.y)) {
                return point;
            }
        }
        return std::nullopt;
    }
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbMultiPoint:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) {
            if (!part->IsEmpty()) {
                if (auto point = labelAnchor(*part)) {
                    return point;
                }
            }
        }
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

void MeshBuilder::readLabel(std::string_view name, const OGRGeometry& geometry, const OGRFeature& feature, bool hasBody) {
    auto label = encLabel(name, feature);
    if (!label) {
        return;
    }
    if (hasBody && isPoint(feature)) label->besideMark = true;
    auto point = labelAnchor(geometry);
    if (point) {
        const auto scamin = sourceScale(feature);
        const double naturalLimit = nativePixel_ * label->scaleFactor;
        const auto cutoff = scamin > 0 ? std::min(naturalLimit, scamin * projectedPixel_) : naturalLimit;
        const auto parent = hasBody && wkbFlatten(geometry.getGeometryType()) == wkbPoint ? featureIdentity_ : 0;
        const bool major = name == "SEAARE" || (chart_.usageBand <= 3 && (name == "LNDARE" || name == "LNDRGN"));
        store_.addLabel({*point, std::move(*label), cutoff, std::nullopt, reliefGeographicClass(name),
                         sourceRecord_, featureIdentity_, parent, scamin, major});
    }
}

double MeshBuilder::textWidth(std::u32string_view codes, double size) {
    const auto& symbols = BasicSymbols::get();
    return std::accumulate(codes.begin(), codes.end(), 0.0, [&](double width, char32_t code) {
        return width + symbols.glyph(code).advance;
    }) * size / BasicSymbols::textSize;
}

// Draws from the west end of the baseline and returns the east end.
double MeshBuilder::drawText(Tile& tile, Point point, std::u32string_view codes, Point at, double size, Color color) {
    const auto& symbols = BasicSymbols::get();
    const auto scale = size / BasicSymbols::textSize;
    for (const auto code : codes) {
        const auto& glyph = symbols.glyph(code);
        if (code != U' ') sprite(tile, point, glyph, color, at, {scale, scale});
        at.x += glyph.advance * scale;
    }
    return at.x;
}

namespace {

std::vector<std::u32string> labelLines(std::string_view text) {
    std::vector<std::u32string> lines;
    while (!text.empty()) {
        const auto line = text.substr(0, text.find('\n'));
        if (!line.empty()) lines.push_back(chart1_label_codes(line));
        text.remove_prefix(std::min(line.size() + 1, text.size()));
    }
    return lines;
}

} // namespace

void MeshBuilder::drawLabels() {
    if (!store_.hasLabels()) return;
    constexpr std::array factors{2.0, 1.25, 0.8, 0.5, 0.32, 0.2, 0.12, 0.07};
    for (double factor : factors) {
        const double scale = std::max(0.025, factor * nativePixel_);
        store_.clearBoxes();
        const auto boundsAt = [scale](Point point, Bounds offsets) {
            return Bounds{point.x + offsets.west * scale, point.y + offsets.south * scale,
                          point.x + offsets.east * scale, point.y + offsets.north * scale};
        };
        // Half the width and height of the text, with a small gap around it.
        const auto labelSize = [](const EncLabel& label) {
            double width = 0;
            const auto lines = labelLines(label.text);
            for (const auto& line : lines) width = std::max(width, textWidth(line, BasicSymbols::textSize));
            return Point{width / 2 + 3, std::max<std::size_t>(lines.size(), 1) * labelLinePitch / 2 + 1};
        };
        const auto labelBounds = [&](const LabelCandidate& candidate, Point offset, Point size) {
            return boundsAt(candidate.point, {offset.x - size.x, offset.y - size.y,
                                              offset.x + size.x, offset.y + size.y});
        };
        store_.obstacles([&](const DepthObstacle& hazard) {
            if (hazard.cutoff >= scale) store_.occupy(boundsAt(hazard.point, hazard.offsets), false);
        });
        store_.soundings([&](sqlite3_int64, const Sounding& sounding) {
            if (sounding.visibleCutoff >= scale) {
                store_.occupy(boundsAt(sounding.point, soundingTextOffsets(sounding)), false);
            }
        });
        store_.labels([&](sqlite3_int64, const LabelCandidate& candidate) {
            if (candidate.label.kind != EncLabelKind::feature && candidate.cutoff >= scale) {
                store_.occupy(boundsAt(candidate.point, {-9, -9, 12, 11}), false);
            }
            if (candidate.offset) {
                store_.occupy(labelBounds(candidate, *candidate.offset, labelSize(candidate.label)), false);
            }
        });
        store_.labels([&](sqlite3_int64 id, LabelCandidate candidate) {
            checkStop(stop_);
            if (candidate.offset || candidate.cutoff < scale) {
                return;
            }
            const auto size = labelSize(candidate.label);
            constexpr std::array<Point, 6> lightOffsets{{{0, -19}, {0, -36}, {0, 24}, {0, 42}, {0, -53}, {0, 57}}};
            constexpr std::array<Point, 6> fogOffsets{{{0, 23}, {0, 40}, {0, -34}, {0, -51}, {0, 57}, {0, -69}}};
            const std::array<Point, 1> featureOffset{{{0, candidate.label.besideMark ? -16.0 : 0.0}}};
            const auto offsets = candidate.label.kind == EncLabelKind::light ? std::span<const Point>(lightOffsets) :
                candidate.label.kind == EncLabelKind::fogSignal ? std::span<const Point>(fogOffsets) :
                std::span<const Point>(featureOffset);
            const auto fits = [&](Point offset) { return store_.occupy(labelBounds(candidate, offset, size), true); };
            if (const auto place = std::ranges::find_if(offsets, fits); place != offsets.end()) {
                candidate.offset = *place;
            } else if (candidate.label.kind != EncLabelKind::feature && size.x <= 40) {
                const std::array<Point, 2> beside{{{size.x + 11, 0}, {-size.x - 11, 0}}};
                if (const auto place = std::ranges::find_if(beside, fits); place != beside.end()) {
                    candidate.offset = *place;
                }
            }
            if (!candidate.offset) {
                return;
            }
            store_.labelOffset(id, *candidate.offset);
            selectFeature(candidate.sourceRecord);
            const auto pass = candidate.label.kind == EncLabelKind::feature ? Pass::labels : Pass::signalLabels;
            auto& tile = tileFor(pass, scale, candidate.point, ChartLayer::symbols);
            const auto first = static_cast<std::uint32_t>(tile.vertices.size());
            const auto lines = labelLines(candidate.label.text);
            // Center the letters between the baseline and the top of a capital.
            auto baseline = candidate.offset->y - 4.8 + (static_cast<double>(lines.size()) - 1) * labelLinePitch / 2;
            for (const auto& line : lines) {
                const auto width = textWidth(line, BasicSymbols::textSize);
                drawText(tile, candidate.point, line, {candidate.offset->x - width / 2, baseline},
                         BasicSymbols::textSize, ink);
                baseline -= labelLinePitch;
            }
            if (candidate.geographic) tile.markRelief(ReliefKind::geographicLabel, first);
            const auto kind = candidate.geographic ? LayoutKind::name :
                candidate.label.kind == EncLabelKind::feature ? LayoutKind::text : LayoutKind::navigationText;
            const auto category = candidate.majorGeographic ? VisibilityClass::majorGeographic :
                candidate.geographic ? VisibilityClass::geographic :
                kind == LayoutKind::navigationText ? VisibilityClass::lightText : VisibilityClass::annotation;
            const VisibilityMetadata visibility{.feature = candidate.feature, .parent = candidate.parent,
                .sourceScale = candidate.sourceScale, .fallbackMpp = kind == LayoutKind::navigationText ? 5.0F : 0.0F,
                .category = category, .source = candidate.sourceScale ? ScaleSource::s57 : ScaleSource::none};
            markAnnotation(tile, nextLayoutGroup(), first, kind, visibility,
                           static_cast<float>(candidate.label.priority), true);
        });
    }
}

} // namespace basic_enc_detail

} // namespace chart
