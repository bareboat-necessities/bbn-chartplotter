/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/conversion.hpp"

#include "enc/feature_model_gdal.hpp"
#include "enc/s57_crosswalk.hpp"
#include "legacy_cm93v2/attributes.hpp"
#include "legacy_cm93v2/offsets.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <ranges>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace chart::cm93 {
namespace {

// S-57 record names.
constexpr std::int64_t isolatedNode = 110, connectedNode = 120, edgeRecord = 130;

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
    {"LAKSHR", "COALNE"}, // S-57 has one class for every shore.
    {"RIVBNK", "COALNE"},
    {"CANBNK", "COALNE"},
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

// How to draw a class that S-57 does not have and that is like no S-57 class.
// S-57 has the class NEWOBJ for this purpose. Its attribute SYMINS holds S-52
// instructions, here the ones that OpenCPN uses.
struct DrawingRule {
    std::string_view source, name;
    std::string_view line{}; // The instruction for a line.
    std::string_view text{}; // The attribute with the text at a point.
};

constexpr DrawingRule drawingRules[]{
    {"TRFLNE", "Traffic line", "LS(DASH,2,CHMGD)"},
    {"RESTRC", "Boundary", "LS(DASH,1,CHMGD)"},
    {"_cmapl", "Chart line", "LS(SOLD,1,CHMGD)"},
    {"_texto", chartTextClass, {}, "_texta"},
    {"ANNOTA", chartTextClass, {}, "ANTXT1"},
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

// CM93 writes many names twice, in the named area and as text on the chart.
bool labelledArea(std::string_view name) {
    return contains({"BUAARE", "LNDARE", "LNDRGN", "SEAARE"}, name);
}

// The classes of S-57 have six capitals or underscores, like M_COVR.
bool s57Class(std::string_view name) {
    return !name.starts_with('_') && std::ranges::all_of(name, [](char c) { return (c >= 'A' && c <= 'Z') || c == '_'; });
}

std::string capitals(std::string text) {
    for (auto& c : text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return text;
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

template<class Rules>
auto ruleOf(const Rules& rules, std::string_view name) {
    const auto rule = std::ranges::find_if(rules, [&](const auto& item) { return item.source == name; });
    return rule == std::end(rules) ? nullptr : &*rule;
}

std::string textInstruction(std::string_view text) {
    std::string result = "TX('";
    for (const auto c : text) {
        if (c == '\'') result += c; // Doubled within a literal.
        result += static_cast<unsigned char>(c) < ' ' ? ' ' : c;
    }
    return result + "',3,1,2,'15110',0,0,CHBLK,26)";
}

// Keeps longitudes within 180 degrees as other charts do. The next point of a
// line across the antimeridian then lies on the other side.
void wrapLongitudes(OGRGeometry& geometry) {
    OGREnvelope extent;
    geometry.getEnvelope(&extent);
    if (extent.MinX >= -180 && extent.MaxX <= 180) return;
    class Wrap : public OGRDefaultGeometryVisitor {
    public:
        explicit Wrap(double turn) : turn_(turn) {}
        using OGRDefaultGeometryVisitor::visit;
        void visit(OGRPoint* point) override {
            const auto longitude = point->getX() + turn_;
            point->setX(longitude > 180 ? longitude - 360 : longitude < -180 ? longitude + 360 : longitude);
        }

    private:
        double turn_;
    };
    // An object on the far side only does not start with the longitude 180.
    Wrap wrap(extent.MinX >= 180 ? -360 : extent.MaxX <= -180 ? 360 : 0);
    geometry.accept(&wrap);
}

void setGeometry(ChartFeature& record, OGRGeometry& geometry) {
    wrapLongitudes(geometry);
    setFeatureGeometry(record, geometry);
}

class GeometryBuilder {
public:
    GeometryBuilder(const Cell& cell, const Dictionary& dictionary, bool applyOffsets) : cell_(cell) {
        if (applyOffsets) offsets_.emplace(cell, dictionary);
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> build(const CellObject& object) const {
        switch (object.shape) {
        case Shape::point: return std::make_unique<OGRPoint>(point(cell_.points[object.element]));
        case Shape::line: return line(object);
        case Shape::area: return area(object);
        case Shape::soundings: return soundings(object);
        case Shape::none: break;
        }
        return nullptr;
    }

    [[nodiscard]] OGRPoint point(GridPoint position) const {
        const auto [longitude, latitude] = cell_.position(position, offsets_ ? offsets_->at(position) : GridOffset{});
        return {longitude, latitude};
    }

    [[nodiscard]] OGRLineString edge(std::span<const GridPoint> points) const {
        const std::vector<std::vector<GridPoint>> run{{points.begin(), points.end()}};
        OGRLineString result;
        fill(result, run.front(), offsets_ ? offsets_->at(centreOf(run)) : GridOffset{});
        return result;
    }

    // The outer rectangle of an area, which can continue beyond 180 degrees.
    [[nodiscard]] Bounds bounds(const CellObject& object) const {
        const auto rings = cell_.rings(object);
        Bounds result;
        if (rings.empty()) return result;
        const auto offset = offsetOf(object, rings);
        for (const auto position : rings.front()) result.include(cell_.position(position, offset));
        return result;
    }

private:
    [[nodiscard]] GridOffset offsetOf(const CellObject& object, const std::vector<std::vector<GridPoint>>& rings) const {
        return offsets_ ? offsets_->of(object, centreOf(rings)) : GridOffset{};
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> line(const CellObject& object) const {
        const auto rings = cell_.rings(object);
        if (rings.front().size() < 2) return nullptr;
        auto result = std::make_unique<OGRLineString>();
        fill(*result, rings.front(), offsetOf(object, rings));
        return result;
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> area(const CellObject& object) const {
        const auto rings = cell_.rings(object);
        const auto offset = offsetOf(object, rings);
        auto result = std::make_unique<OGRPolygon>();
        for (const auto& points : rings) {
            constexpr std::size_t triangle = 4; // With its first corner repeated.
            if (points.size() < triangle) {
                if (result->IsEmpty()) return nullptr;
                continue;
            }
            auto ring = std::make_unique<OGRLinearRing>();
            fill(*ring, points, offset);
            if (result->addRingDirectly(ring.get()) != OGRERR_NONE) return nullptr;
            static_cast<void>(ring.release());
        }
        if (result->IsEmpty()) return nullptr;
        return result;
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> soundings(const CellObject& object) const {
        const auto group = cell_.soundings[object.element];
        if (group.empty()) return nullptr;
        std::vector<std::vector<GridPoint>> positions(1);
        for (const auto& sounding : group) positions.front().push_back(sounding.position);
        const auto offset = offsetOf(object, positions);
        auto result = std::make_unique<OGRMultiPoint>();
        for (const auto& [position, depth] : group) {
            const auto [longitude, latitude] = cell_.position(position, offset);
            const OGRPoint sounding(longitude, latitude, depth);
            if (result->addGeometry(&sounding) != OGRERR_NONE) return nullptr;
        }
        return result;
    }

    void fill(OGRSimpleCurve& curve, const std::vector<GridPoint>& points, GridOffset offset) const {
        curve.setNumPoints(static_cast<int>(points.size()), FALSE);
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto [longitude, latitude] = cell_.position(points[i], offset);
            curve.setPoint(static_cast<int>(i), longitude, latitude);
        }
    }

    const Cell& cell_;
    std::optional<Offsets> offsets_;
};

// S-57 states the quality of a position on edges and nodes, CM93 on objects.
int positionQuality(const CellObject& object, const Dictionary& dictionary) {
    int quality{};
    readAttributes(object, dictionary, [&](std::uint8_t code, const AttributeValue& value) {
        if (dictionary.attributes[code].name == "QUAPOS") quality = static_cast<int>(number(value).value_or(0));
    });
    return quality >= 1 && quality <= 11 ? quality : 0;
}

} // namespace

CellDescription describe(const Cell& cell, const Dictionary& dictionary, bool applyOffsets) {
    CellDescription result;
    result.offset = Offsets(cell, dictionary).largest();
    const GeometryBuilder geometry(cell, dictionary, applyOffsets);
    for (const auto& object : cell.objects) {
        if (object.shape != Shape::area || dictionary.classes[object.classNumber] != coverageClass) continue;
        if (const auto bounds = geometry.bounds(object); bounds.west < bounds.east && bounds.south < bounds.north) {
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
        : owner_(owner), prefix_(owner.cell_ + '.' + name + '.'), cell_(cell),
          geometry_(cell, owner.dictionary_, owner.applyOffsets_) {}

    void convert() {
        collectAreaNames();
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

    void collectAreaNames() {
        for (const auto& object : cell_.objects) {
            if (!labelledArea(className(object))) continue;
            readAttributes(object, owner_.dictionary_, [&](std::uint8_t code, const AttributeValue& value) {
                if (owner_.dictionary_.attributes[code].name == "OBJNAM") areaNames_.insert(capitals(attributeText(value)));
            });
        }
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
                auto point = geometry_.point(position);
                setGeometry(record, point);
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
            auto line = geometry_.edge(points);
            setGeometry(record, line);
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
            auto point = geometry_.point(position);
            setGeometry(record, point);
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
        const auto* drawing = ruleOf(drawingRules, original);
        if (const auto* rule = ruleOf(classRules, original)) {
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
        } else if (drawing) {
            if (const auto instruction = drawingInstruction(*drawing, object.shape, fields); !instruction.empty()) {
                name = "NEWOBJ";
                fields.add("CM93_CLASS", original);
                fields.add("CLSNAM", std::string(drawing->name));
                fields.add("SYMINS", instruction);
            }
        }
        if (primitive == 1 && aidToNavigation(original)) {
            // Many aids have their name in the free text.
            if (const auto* text = fields.find("INFORM"); text && !fields.find("OBJNAM")) fields.add("OBJNAM", *text);
        }
        fields.add("GRUP", std::int64_t{primitive == 3 && skinOfTheEarth(name) ? 1 : 2});
        // Portrayal marks a class that S-57 does not have as unknown. The prefix
        // of the S-57 cartographic objects keeps it in the index undrawn.
        const bool drawable = name == "NEWOBJ" || (s57Class(name) && !drawing);
        record.sourceType = drawable ? std::string(name) : '$' + std::string(name);
        if (geometry && !drawable && !drawing) ++owner_.result_.undrawn[original];
        addTopology(object, fields);
        addChildren(object, fields);
        if (geometry) setGeometry(record, *geometry);
        normalizeS57Record(record);
        owner_.consume_(record);
        ++owner_.result_.objects;
        return name == "M_COVR" && geometry;
    }

    // Returns nothing for an object that has nothing to draw. Text is also the
    // name of its object, by which it can be found.
    std::string drawingInstruction(const DrawingRule& rule, Shape shape, Fields& fields) const {
        if (shape == Shape::line) return std::string(rule.line);
        if (shape != Shape::point || rule.text.empty()) return {};
        const auto* value = fields.find(rule.text);
        const auto text = value ? attributeText(*value) : std::string{};
        if (text.empty() || areaNames_.contains(capitals(text))) return {};
        fields.addMissing("OBJNAM", text);
        return textInstruction(text);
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
        setGeometry(record, polygon);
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
    std::unordered_set<std::string> areaNames_;
};

void Converter::convert(char part, const Cell& cell) {
    result_.rejected += cell.rejectedObjects;
    Part(*this, part, cell).convert();
}

} // namespace chart::cm93
