/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/conversion.hpp"

#include "enc/feature_model_gdal.hpp"
#include "enc/s57_crosswalk.hpp"
#include "legacy_cm93v2/attributes.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <ranges>
#include <unordered_map>
#include <utility>

namespace chart::cm93 {
namespace {

// S-57 record names.
constexpr std::int64_t isolatedNode = 110, connectedNode = 120, edgeRecord = 130;

constexpr std::string_view coverageClass = "_m_sor";

// The S-57 class of an object that CM93 names differently. An attribute that
// the class of CM93 implied is added unless the object has its own value.
struct ClassRule {
    std::string_view source, target;
    std::string_view attribute{};
    int value{};
};

constexpr ClassRule classRules[]{
    {coverageClass, "M_COVR", "CATCOV", 1},
    {"ITDARE", "DEPARE", "DRVAL2", 0}, // Falls dry between the tides.
    {"ZEMCNT", "DEPCNT", "VALDCO", 0},
    {"SPOGRD", "DMPGRD", "CATDPG", 5}, // Spoil ground.
    {"FSHHAV", "OBSTRN", "CATOBS", 5}, // Fish haven.
    {"OFSPRD", "OSPARE"},
    {"CHNWIR", "CBLSUB", "CATCBL", 6}, // Mooring cable or chain.
    {"ACHPNT", "ACHARE"},
    {"BUIREL", "BUISGL", "FUNCTN", 20}, // Church.
    {"MONUMT", "LNDMRK", "CATLMK", 9},
    {"TOWERS", "LNDMRK", "CATLMK", 17},
    {"_extgn", "LIGHTS", "STATUS", 11}, // Extinguished.
    {"_boygn", "BOYSPP"},
    {"_bcngn", "BCNSPP"},
    {"_slgto", "BCNSPP"},
    {"GENNAV", "BCNSPP"},
};

// COLMAR counts colours and their combinations in one list.
constexpr std::array<std::string_view, 19> markColours{
    "", "4", "2", "3", "6", "1", "11", "2,6", "2,6,2", "6,2", "6,2,6", "3,1", "4,3,4", "3,4,3", "2,3,2", "6,3,6",
    "4,3", "3,4", "4,1",
};

bool contains(std::initializer_list<std::string_view> names, std::string_view name) {
    return std::ranges::find(names, name) != names.end();
}

// Group 1 covers the whole cell without gaps and stays visible at any scale.
bool skinOfTheEarth(std::string_view name) {
    return contains({"DEPARE", "DRGARE", "FLODOC", "HULKES", "LNDARE", "PONTON", "UNSARE"}, name);
}

bool aidToNavigation(std::string_view name) {
    return name.starts_with("LIT") || name == "LIGHTS" || name.starts_with("BCN") || name.starts_with("BOY") ||
           contains({"_slgto", "_boygn", "_bcngn", "_extgn", "TOWERS"}, name);
}

std::optional<double> number(const AttributeValue& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) return static_cast<double>(*integer);
    if (const auto* real = std::get_if<double>(&value)) return *real;
    return std::nullopt;
}

// S-57 writes 1 May of every year as --0501.
std::string dateText(std::int64_t value) {
    auto text = std::to_string(value);
    if (value > 0 && value <= 1231) text = "--" + std::string(4 - std::min<std::size_t>(4, text.size()), '0') + text;
    return text;
}

class Fields {
public:
    explicit Fields(std::vector<FeatureAttribute>& fields) : fields_(fields) {}

    void add(std::string_view name, AttributeValue value) { fields_.emplace_back(FeatureName(name), std::move(value)); }
    void addMissing(std::string_view name, AttributeValue value) {
        if (!find(name)) add(name, std::move(value));
    }
    [[nodiscard]] const AttributeValue* find(std::string_view name) const { return featureAttribute(fields_, name); }

    // Spells a decoded value like an S-57 cell does.
    void addDecoded(std::string_view name, AttributeValue value) {
        if (name == "COLMAR") {
            const auto code = number(value).value_or(0);
            if (code >= 1 && code < markColours.size() && !find("COLOUR")) {
                add("COLOUR", std::string(markColours[static_cast<std::size_t>(code)]));
            }
        }
        const auto* integer = std::get_if<std::int64_t>(&value);
        if (integer && contains({"DATSTA", "DATEND", "PERSTA", "PEREND", "SORDAT", "RECDAT", "SURSTA", "SUREND"}, name)) {
            value = dateText(*integer);
        } else if (integer) {
            // S-57 lists are single codes in CM93 for some attributes.
            const auto* definition = s57Attribute(name);
            if (definition && definition->kind == ValueKind::list) value = std::to_string(*integer);
        }
        add(name, std::move(value));
    }

private:
    std::vector<FeatureAttribute>& fields_;
};

// "...|...|R SPAR|..." describes a mark of the U.S. waterways in words.
void addWaterwayMark(Fields fields, const std::string& description) {
    std::string_view colour(description);
    for (int column = 0; column < 2; ++column) {
        const auto bar = colour.find('|');
        if (bar == colour.npos) return;
        colour.remove_prefix(bar + 1);
    }
    const bool spar = description.find("SPAR") != description.npos || description.find("Spar") != description.npos;
    const auto* colours = colour.starts_with("W/O") ? "1,11" : colour.starts_with('R') ? "3" :
        colour.starts_with('G') ? "4" : spar ? "2" : nullptr;
    if (!colours) return;
    fields.addMissing("COLOUR", std::string(colours));
    fields.addMissing("BOYSHP", std::int64_t{spar ? 5 : 4}); // Otherwise a pillar.
    if (colour.starts_with("W/O")) fields.addMissing("COLPAT", std::string("1"));
}

const ClassRule* classRule(std::string_view name) {
    const auto rule = std::ranges::find(classRules, name, &ClassRule::source);
    return rule == std::end(classRules) ? nullptr : &*rule;
}

class GeometryBuilder {
public:
    explicit GeometryBuilder(const Cell& cell) : cell_(cell) {}

    [[nodiscard]] std::unique_ptr<OGRGeometry> build(const CellObject& object) const {
        switch (object.shape) {
        case Shape::point: return std::make_unique<OGRPoint>(point(cell_.points[object.element]));
        case Shape::line: return line(object);
        case Shape::area: return area(object);
        case Shape::soundings: return soundings(cell_.soundings[object.element]);
        case Shape::none: break;
        }
        return nullptr;
    }

    [[nodiscard]] OGRPoint point(GridPoint position) const {
        const auto [longitude, latitude] = cell_.position(position);
        return {longitude, latitude};
    }

    // The grid points of the edges in their drawing order. Neighbouring edges
    // share a point, which is kept once.
    [[nodiscard]] std::vector<std::vector<GridPoint>> rings(const CellObject& object, bool closed) const {
        std::vector<std::vector<GridPoint>> result(1);
        for (const auto use : object.edges) {
            const auto edge = cell_.edges[use.edge];
            auto& ring = result.back();
            const auto append = [&](GridPoint next) {
                if (ring.empty() || ring.back() != next) ring.push_back(next);
            };
            if (use.reversed) std::ranges::for_each(edge | std::views::reverse, append);
            else std::ranges::for_each(edge, append);
            if (closed && ring.size() > 1 && ring.front() == ring.back()) result.emplace_back();
        }
        // An open rest cannot bound an area.
        if (closed) result.pop_back();
        return result;
    }

private:
    [[nodiscard]] std::unique_ptr<OGRGeometry> line(const CellObject& object) const {
        const auto points = rings(object, false).front();
        if (points.size() < 2) return nullptr;
        auto result = std::make_unique<OGRLineString>();
        fill(*result, points);
        return result;
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> area(const CellObject& object) const {
        auto result = std::make_unique<OGRPolygon>();
        for (const auto& points : rings(object, true)) {
            constexpr std::size_t triangle = 4; // With its first corner repeated.
            if (points.size() < triangle) {
                if (result->IsEmpty()) return nullptr;
                continue;
            }
            auto ring = std::make_unique<OGRLinearRing>();
            fill(*ring, points);
            if (result->addRingDirectly(ring.get()) != OGRERR_NONE) return nullptr;
            static_cast<void>(ring.release());
        }
        if (result->IsEmpty()) return nullptr;
        return result;
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> soundings(std::span<const GridSounding> group) const {
        if (group.empty()) return nullptr;
        auto result = std::make_unique<OGRMultiPoint>();
        for (const auto& [position, depth] : group) {
            const auto [longitude, latitude] = cell_.position(position);
            const OGRPoint sounding(longitude, latitude, depth);
            if (result->addGeometry(&sounding) != OGRERR_NONE) return nullptr;
        }
        return result;
    }

    void fill(OGRSimpleCurve& curve, const std::vector<GridPoint>& points) const {
        curve.setNumPoints(static_cast<int>(points.size()), FALSE);
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto [longitude, latitude] = cell_.position(points[i]);
            curve.setPoint(static_cast<int>(i), longitude, latitude);
        }
    }

    const Cell& cell_;
};

Bounds boundsOf(const Cell& cell, const std::vector<GridPoint>& points) {
    Bounds bounds;
    for (const auto point : points) bounds.include(cell.position(point));
    return bounds;
}

// S-57 states the quality of a position on edges and nodes, CM93 on objects.
int positionQuality(const CellObject& object, const Dictionary& dictionary) {
    int quality{};
    readAttributes(object, dictionary, [&](std::uint8_t code, const AttributeValue& value) {
        if (dictionary.attributes[code].name == "QUAPOS") quality = static_cast<int>(number(value).value_or(0));
    });
    return quality >= 1 && quality <= 11 ? quality : 0;
}

} // namespace

CellDescription describe(const Cell& cell, const Dictionary& dictionary) {
    CellDescription result;
    const GeometryBuilder geometry(cell);
    for (const auto& object : cell.objects) {
        if (object.shape != Shape::area || dictionary.classes[object.classNumber] != coverageClass) continue;
        const auto rings = geometry.rings(object, true);
        if (rings.empty()) continue;
        if (const auto bounds = boundsOf(cell, rings.front()); bounds.west < bounds.east && bounds.south < bounds.north) {
            result.coverage.push_back(bounds);
        }
        readAttributes(object, dictionary, [&](std::uint8_t code, const AttributeValue& value) {
            const auto& name = dictionary.attributes[code].name;
            if (name != "RECDAT" && name != "_dgdat") return;
            const auto date = attributeText(value);
            if (date.size() == 8 && date.find_first_not_of("0123456789") == date.npos) {
                result.issueDate = std::max(result.issueDate, date);
            }
        });
    }
    if (result.coverage.empty()) result.coverage.push_back(cell.extent());
    return result;
}

class Converter::Part {
public:
    Part(Converter& owner, char name, const Cell& cell)
        : owner_(owner), prefix_(owner.cell_ + '.' + name + '.'), cell_(cell), geometry_(cell) {}

    void convert() {
        emitEdges();
        emitIsolatedNodes();
        bool covered{};
        for (const auto& object : cell_.objects) {
            checkStop();
            covered |= convert(object);
        }
        if (!covered) emitExtent();
        if (!cell_.objects.empty()) owner_.objects_ += cell_.objects.back().index + 1;
    }

private:
    void checkStop() const {
        if (owner_.stop_.stop_requested()) throw std::runtime_error("CM93 conversion canceled");
    }

    [[nodiscard]] const std::string& className(const CellObject& object) const {
        return owner_.dictionary_.classes[object.classNumber];
    }

    static ChartFeature spatialRecord(const char* layer, std::int64_t kind, std::int64_t id) {
        ChartFeature record;
        record.kind = RecordKind::spatial;
        record.sourceType = layer;
        record.sourceId = std::string(layer) + ':' + std::to_string(id);
        Fields fields(record.sourceAttributes);
        fields.add("RCNM", kind);
        fields.add("RCID", id);
        return record;
    }

    void emitEdges() {
        std::vector<int> qualities(cell_.edges.size());
        for (const auto& object : cell_.objects) {
            if (object.shape != Shape::line) continue;
            if (const auto quality = positionQuality(object, owner_.dictionary_)) {
                for (const auto use : object.edges) qualities[use.edge] = std::max(qualities[use.edge], quality);
            }
        }
        std::unordered_map<std::uint32_t, std::int64_t> nodes;
        const auto node = [&](GridPoint position) {
            const auto [found, added] = nodes.try_emplace(key(position), owner_.nodes_ + 1);
            if (added) {
                ++owner_.nodes_;
                auto record = spatialRecord("ConnectedNode", connectedNode, found->second);
                setFeatureGeometry(record, geometry_.point(position));
                owner_.consume_(record);
            }
            return found->second;
        };
        firstEdge_ = owner_.edges_ + 1;
        for (std::size_t edge = 0; edge < cell_.edges.size(); ++edge) {
            checkStop();
            const auto points = cell_.edges[edge];
            if (points.size() < 2) continue;
            const auto start = node(points.front()), end = node(points.back());
            auto record = spatialRecord("Edge", edgeRecord, firstEdge_ + static_cast<std::int64_t>(edge));
            Fields fields(record.sourceAttributes);
            if (qualities[edge]) fields.add("QUAPOS", std::int64_t{qualities[edge]});
            fields.add("NAME_RCNM_0", connectedNode);
            fields.add("NAME_RCID_0", start);
            fields.add("TOPI_0", std::int64_t{1}); // Beginning node.
            fields.add("NAME_RCNM_1", connectedNode);
            fields.add("NAME_RCID_1", end);
            fields.add("TOPI_1", std::int64_t{2}); // End node.
            OGRLineString line;
            line.setNumPoints(static_cast<int>(points.size()), FALSE);
            for (std::size_t i = 0; i < points.size(); ++i) {
                const auto [longitude, latitude] = cell_.position(points[i]);
                line.setPoint(static_cast<int>(i), longitude, latitude);
            }
            setFeatureGeometry(record, line);
            linkS57Record(record);
            owner_.consume_(record);
        }
        owner_.edges_ += static_cast<std::int64_t>(cell_.edges.size());
    }

    // Objects at one position share a node, which ties the sectors of a light.
    void emitIsolatedNodes() {
        for (const auto& object : cell_.objects) {
            if (object.shape != Shape::point) continue;
            const auto position = cell_.points[object.element];
            const auto [found, added] = isolated_.try_emplace(key(position), owner_.nodes_ + 1);
            if (!added) continue;
            ++owner_.nodes_;
            auto record = spatialRecord("IsolatedNode", isolatedNode, found->second);
            if (const auto quality = positionQuality(object, owner_.dictionary_)) {
                Fields(record.sourceAttributes).add("QUAPOS", std::int64_t{quality});
            }
            setFeatureGeometry(record, geometry_.point(position));
            owner_.consume_(record);
        }
    }

    // Returns whether the object says where the file has data.
    bool convert(const CellObject& object) {
        const std::string& original = className(object);
        if (original.empty()) {
            ++owner_.result_.rejected;
            return false;
        }
        const auto geometry = geometry_.build(object);
        if (!geometry && object.shape != Shape::none) {
            ++owner_.result_.rejected;
            return false;
        }
        ChartFeature record;
        record.sourceId = prefix_ + std::to_string(object.index);
        const auto primitive = object.shape == Shape::point || object.shape == Shape::soundings ? 1
            : object.shape == Shape::line ? 2 : object.shape == Shape::area ? 3 : 255;
        Fields fields(record.sourceAttributes);
        fields.add("RCID", owner_.objects_ + object.index + 1);
        fields.add("PRIM", std::int64_t{primitive});
        fields.add("LNAM", record.sourceId);
        if (!readAttributes(object, owner_.dictionary_, [&](std::uint8_t code, AttributeValue value) {
            if (const auto& name = owner_.dictionary_.attributes[code].name; !name.empty()) fields.addDecoded(name, std::move(value));
        })) ++owner_.result_.partAttributes;

        std::string_view name = original;
        if (const auto* rule = classRule(original)) {
            name = rule->target;
            fields.add("CM93_CLASS", original);
            if (const auto* mark = fields.find("_slgta")) addWaterwayMark(fields, attributeText(*mark));
            if (original == "_slgto" && fields.find("BOYSHP")) name = "BOYSPP";
            // An intertidal area may still name its own depths.
            if (!rule->attribute.empty() && !(original == "ITDARE" && fields.find("DRVAL1"))) {
                const auto* definition = s57Attribute(rule->attribute);
                const bool list = definition && definition->kind == ValueKind::list;
                fields.addMissing(rule->attribute, list ? AttributeValue(std::to_string(rule->value))
                    : AttributeValue(std::int64_t{rule->value}));
            }
        }
        if (primitive == 1 && aidToNavigation(original)) {
            // Many aids have their name in the free text.
            if (const auto* text = fields.find("INFORM"); text && !fields.find("OBJNAM")) fields.add("OBJNAM", *text);
        }
        fields.add("GRUP", std::int64_t{primitive == 3 && skinOfTheEarth(name) ? 1 : 2});
        record.sourceType = name;
        addTopology(object, fields);
        addChildren(object, fields);
        if (geometry) setFeatureGeometry(record, *geometry);
        normalizeS57Record(record);
        // Portrayal has no rule for a class without an S-101 type. The prefix
        // of the S-57 cartographic objects keeps it in the index undrawn.
        if (record.type.empty()) record.sourceType = '$' + std::string(name);
        owner_.consume_(record);
        ++owner_.result_.objects;
        return name == "M_COVR" && geometry;
    }

    void addTopology(const CellObject& object, Fields& fields) const {
        std::vector<std::int64_t> kinds, ids, orientation;
        if (object.shape == Shape::point) {
            kinds.push_back(isolatedNode);
            ids.push_back(isolated_.at(key(cell_.points[object.element])));
            orientation.push_back(255); // Not applicable.
        }
        for (const auto use : object.edges) {
            if (cell_.edges[use.edge].size() < 2) continue;
            kinds.push_back(edgeRecord);
            ids.push_back(firstEdge_ + use.edge);
            orientation.push_back(use.reversed ? 2 : 1);
        }
        if (kinds.empty()) return;
        fields.add("NAME_RCNM", std::move(kinds));
        fields.add("NAME_RCID", std::move(ids));
        fields.add("ORNT", std::move(orientation));
    }

    void addChildren(const CellObject& object, Fields& fields) const {
        if (object.children.empty()) return;
        std::vector<std::string> names;
        for (const auto child : object.children) names.push_back(prefix_ + std::to_string(child));
        constexpr std::int64_t slave = 2, peer = 3;
        fields.add("FFPT_RIND", std::vector<std::int64_t>(names.size(), object.shape == Shape::none ? peer : slave));
        fields.add("LNAM_REFS", std::move(names));
    }

    // A file without a coverage object has data in its whole rectangle.
    void emitExtent() {
        const auto& extent = cell_.extent();
        OGRLinearRing ring;
        ring.addPoint(extent.west, extent.south);
        ring.addPoint(extent.east, extent.south);
        ring.addPoint(extent.east, extent.north);
        ring.addPoint(extent.west, extent.north);
        ring.closeRings();
        OGRPolygon polygon;
        polygon.addRing(&ring);
        ChartFeature record;
        record.sourceType = "M_COVR";
        record.sourceId = prefix_ + "extent";
        Fields fields(record.sourceAttributes);
        fields.add("PRIM", std::int64_t{3});
        fields.add("LNAM", record.sourceId);
        fields.add("CATCOV", std::int64_t{1});
        setFeatureGeometry(record, polygon);
        normalizeS57Record(record);
        owner_.consume_(record);
    }

    static std::uint32_t key(GridPoint position) { return std::uint32_t{position.x} << 16U | position.y; }

    Converter& owner_;
    std::string prefix_; // Of the object names, which are unique among all cells.
    const Cell& cell_;
    GeometryBuilder geometry_;
    std::int64_t firstEdge_{};
    std::unordered_map<std::uint32_t, std::int64_t> isolated_;
};

void Converter::convert(char part, const Cell& cell) {
    result_.rejected += cell.rejectedObjects;
    Part(*this, part, cell).convert();
}

} // namespace chart::cm93
