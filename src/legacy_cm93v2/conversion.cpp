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
#include <numbers>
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
    {"_boygn", "BOYSPP"}, // See markKind for this class and the next ones.
    {"_bcngn", "BCNSPP"},
    {"_slgto", "BCNSPP"},
    {"GENNAV", "BCNSPP", "BCNSHP", 3}, // Beacon tower.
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

// The buoy and beacon class for one kind of mark.
struct MarkKind {
    std::string_view buoy, beacon;
};

// A general buoy or beacon of CM93 does not name its kind. Its category does,
// or else the colours that the IALA system has for one kind of mark only.
MarkKind markKind(bool lateral, bool cardinal, std::string_view colours) {
    if (lateral) return {"BOYLAT", "BCNLAT"};
    if (cardinal || contains({"2,6", "2,6,2", "6,2", "6,2,6"}, colours)) return {"BOYCAR", "BCNCAR"};
    if (contains({"3", "4", "3,4", "4,3", "3,4,3", "4,3,4"}, colours)) return {"BOYLAT", "BCNLAT"};
    if (colours == "2,3,2") return {"BOYISD", "BCNISD"};
    return {"BOYSPP", "BCNSPP"}; // Red and white can be bands of an old mark. Do not call it safe water.
}

// Group 1 covers the whole cell without gaps and stays visible at any scale.
bool skinOfTheEarth(std::string_view name) {
    return contains({"DEPARE", "DRGARE", "FLODOC", "HULKES", "LNDARE", "PONTON", "UNSARE"}, name);
}

bool aidToNavigation(std::string_view name) {
    return name.starts_with("LIT") || name == "LIGHTS" || name.starts_with("BCN") || name.starts_with("BOY") ||
           contains({"_slgto", "_boygn", "_bcngn", "_extgn", "TOWERS"}, name);
}

// What a buoy, beacon or structure ashore carries.
bool equipment(std::string_view name) {
    return contains({"LIGHTS", "_extgn", "TOPMAR", "DAYMAR", "FOGSIG", "RTPBCN", "RETRFL", "RADRFL"}, name);
}

// How likely an object carries the equipment at its position, or 0 if never.
int supportRank(std::string_view name) {
    if (name.starts_with("BOY") || contains({"_boygn", "LITFLT", "LITVES"}, name)) return 3;
    if (name.starts_with("BCN") || contains({"_bcngn", "_slgto", "GENNAV"}, name)) return 2;
    return contains({"LNDMRK", "TOWERS", "MONUMT", "BUIREL", "BUISGL", "SILTNK", "OFSPLF", "MORFAC"}, name) ? 1 : 0;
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
    // The code of an enumeration, where 0 stands for an unknown value.
    [[nodiscard]] int code(std::string_view name) const {
        const auto* value = find(name);
        return value ? static_cast<int>(number(*value).value_or(0)) : 0;
    }
    [[nodiscard]] std::string text(std::string_view name) const {
        const auto* value = find(name);
        return value ? attributeText(*value) : std::string{};
    }
    // Fills in a code that the chart leaves out or gives as unknown.
    void complete(std::string_view name, std::int64_t code) {
        std::erase_if(fields_, [&](const auto& field) { return field.code == name; });
        add(name, code);
    }

    // The combined colours count only where the chart has no list of colours.
    void addMarkColours() {
        const auto code = this->code("COLMAR");
        if (code >= 1 && static_cast<std::size_t>(code) < markColours.size()) {
            addMissing("COLOUR", std::string(markColours[static_cast<std::size_t>(code)]));
        }
    }

    // Spells a decoded value like an S-57 cell does.
    void addDecoded(std::string_view name, AttributeValue value) {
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

// S-101 needs the shape of each mark and shows a question mark without it. Many
// marks in CM93 have none. These shapes say nothing about the side or purpose of
// a mark and have a symbol in all colours. A pillar is also what OpenCPN assumes.
void completeMark(Fields& fields, std::string_view name) {
    const bool buoy = name.starts_with("BOY"), beacon = name.starts_with("BCN");
    if (!buoy && !beacon) return;
    const auto colours = fields.text("COLOUR");
    const auto kind = name.substr(3);
    if (kind == "CAR") {
        const auto category = colours == "2,6" ? 1 : colours == "2,6,2" ? 2 : colours == "6,2" ? 3 : colours == "6,2,6" ? 4 : 0;
        if (category && !fields.code("CATCAM")) fields.complete("CATCAM", category);
    }
    if (colours.find(',') != colours.npos && contains({"CAR", "ISD", "SAW"}, kind)) {
        fields.addMissing("COLPAT", std::string(kind == "SAW" ? "2" : "1")); // Vertical stripes or horizontal bands.
    }
    const auto* shape = buoy ? "BOYSHP" : "BCNSHP";
    // An installation buoy has one symbol for all shapes.
    if (kind == "INB" || fields.code(shape)) return;
    const auto purpose = ',' + fields.text("CATSPM") + ',';
    // Ocean data and large navigational buoys.
    const bool large = purpose.find(",9,") != purpose.npos || purpose.find(",15,") != purpose.npos;
    constexpr int pillar = 4, superbuoy = 7, beaconInGeneral = 5;
    fields.complete(shape, !buoy ? beaconInGeneral : large ? superbuoy : pillar);
    fields.add("CM93_NOTE", std::string("The chart does not state the shape of this mark"));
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
        case Shape::soundings: return soundings(cell_.soundings[object.element]);
        case Shape::none: break;
        }
        return nullptr;
    }

    [[nodiscard]] OGRPoint point(GridPoint grid) const {
        const auto [longitude, latitude] = position(grid);
        return {longitude, latitude};
    }

    [[nodiscard]] OGRLineString edge(std::span<const GridPoint> points) const {
        OGRLineString result;
        fill(result, points);
        return result;
    }

    // The outer rectangle of an area, which can continue beyond 180 degrees.
    [[nodiscard]] Bounds bounds(const CellObject& object) const {
        const auto rings = cell_.rings(object);
        Bounds result;
        if (!rings.empty()) for (const auto grid : rings.front()) result.include(position(grid));
        return result;
    }

private:
    [[nodiscard]] Point position(GridPoint grid) const {
        return cell_.position(grid, offsets_ ? offsets_->at(grid) : GridOffset{});
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> line(const CellObject& object) const {
        const auto points = cell_.rings(object).front();
        if (points.size() < 2) return nullptr;
        auto result = std::make_unique<OGRLineString>();
        fill(*result, points);
        return result;
    }

    [[nodiscard]] std::unique_ptr<OGRGeometry> area(const CellObject& object) const {
        auto result = std::make_unique<OGRPolygon>();
        for (const auto& points : cell_.rings(object)) {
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
        for (const auto& [grid, depth] : group) {
            const auto [longitude, latitude] = position(grid);
            const OGRPoint sounding(longitude, latitude, depth);
            if (result->addGeometry(&sounding) != OGRERR_NONE) return nullptr;
        }
        return result;
    }

    void fill(OGRSimpleCurve& curve, std::span<const GridPoint> points) const {
        curve.setNumPoints(static_cast<int>(points.size()), FALSE);
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto [longitude, latitude] = position(points[i]);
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
        findEquipment();
        emitEdges();
        emitIsolatedNodes();
        bool covered{};
        for (const auto& object : cell_.objects) {
            checkStop();
            covered |= convert(placed(object));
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

    // Many lights and topmarks lie at the position of their buoy without a link
    // to it. Without one they compete with the buoy for the same place on the
    // chart, and only the light stays. S-57 wants all of a mark at one position.
    void findEquipment() {
        std::unordered_set<std::uint16_t> owned;
        std::unordered_map<std::uint32_t, const CellObject*> supports;
        for (const auto& object : cell_.objects) {
            if (object.shape != Shape::none) owned.insert(object.children.begin(), object.children.end());
            const auto rank = object.shape == Shape::point ? supportRank(className(object)) : 0;
            if (!rank) continue;
            auto& support = supports[key(cell_.points[object.element])];
            if (!support || rank > supportRank(className(*support))) support = &object;
        }
        if (supports.empty()) return;
        // The two positions can differ by a few metres, half a millimetre on a harbour chart.
        constexpr double reachMetres = 10;
        constexpr int last = 65'535;
        const auto metres = [&](GridPoint from, GridPoint to) {
            constexpr double metresPerDegree = 111'195;
            const auto a = cell_.position(from), b = cell_.position(to);
            const auto shrink = std::cos((a.y + b.y) / 2 * std::numbers::pi / 180);
            return std::hypot((b.x - a.x) * shrink, b.y - a.y) * metresPerDegree;
        };
        // The grid steps to search. They differ between the two directions and with the latitude.
        const auto stepsWithin = [&](double step) {
            constexpr double most = 64;
            return step > 0 ? static_cast<int>(std::min(std::ceil(reachMetres / step), most)) : 0;
        };
        const auto supportAt = [&](GridPoint position, int lowestRank) {
            const auto same = supports.find(key(position));
            const CellObject* result = same == supports.end() ? nullptr : same->second;
            if (result && supportRank(className(*result)) >= lowestRank) return result;
            result = nullptr;
            const auto neighbour = [](std::uint16_t value) { return static_cast<std::uint16_t>(value ? value - 1 : 1); };
            const int across = stepsWithin(metres(position, {neighbour(position.x), position.y}));
            const int along = stepsWithin(metres(position, {position.x, neighbour(position.y)}));
            double nearest = reachMetres;
            for (int north = std::max(position.y - along, 0); north <= std::min(position.y + along, last); ++north) {
                for (int east = std::max(position.x - across, 0); east <= std::min(position.x + across, last); ++east) {
                    const GridPoint place{static_cast<std::uint16_t>(east), static_cast<std::uint16_t>(north)};
                    const auto found = supports.find(key(place));
                    if (found == supports.end() || supportRank(className(*found->second)) < lowestRank) continue;
                    const auto distance = metres(position, place);
                    if (distance > nearest) continue;
                    nearest = distance;
                    result = found->second;
                }
            }
            return result;
        };
        for (const auto& object : cell_.objects) {
            const auto& name = className(object);
            if (object.shape != Shape::point || !equipment(name) || owned.contains(object.index)) continue;
            const bool mark = name == "TOPMAR" || name == "DAYMAR"; // Of buoys and beacons only.
            if (const auto* support = supportAt(cell_.points[object.element], mark ? 2 : 1)) {
                equipment_[support->index].push_back(object.index);
                places_.emplace(object.index, support->element);
            }
        }
    }

    [[nodiscard]] CellObject placed(CellObject object) const {
        if (const auto found = places_.find(object.index); found != places_.end()) object.element = found->second;
        return object;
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
            const auto position = cell_.points[placed(object).element];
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
            if (std::holds_alternative<std::monostate>(value)) return;
            if (const auto& name = owner_.dictionary_.attributes[code].name; !name.empty()) fields.addDecoded(name, std::move(value));
        })) ++owner_.result_.partAttributes;
        fields.addMarkColours();

        std::string_view name = original;
        const auto* drawing = ruleOf(drawingRules, original);
        if (const auto* rule = ruleOf(classRules, original)) {
            name = rule->target;
            fields.add("CM93_CLASS", original);
            if (const auto* mark = fields.find("_slgta")) addWaterwayMark(fields, attributeText(*mark));
            const bool tower = original == "TOWERS";
            if (contains({"_boygn", "_bcngn", "_slgto", "GENNAV"}, original)) {
                const auto kind = markKind(fields.code("CATLAM") > 0, fields.code("CATCAM") > 0, fields.text("COLOUR"));
                name = original == "_boygn" || (original == "_slgto" && fields.find("BOYSHP")) ? kind.buoy : kind.beacon;
            } else if (tower && fields.code("CATTOW") == 2) {
                name = "SILTNK";
                fields.addMissing("CATSIL", std::int64_t{4}); // Water tower.
            } else if (tower && fields.code("CATTOW") == 3) {
                fields.addMissing("FUNCTN", std::string("31")); // Radio.
            }
            // An intertidal area may still name its own depths.
            if (!rule->attribute.empty() && name != "SILTNK" && !(original == "ITDARE" && fields.find("DRVAL1"))) {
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
        completeMark(fields, name);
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
        if (shape == Shape::line) {
            const bool dashed = rule.source == "_cmapl" && fields.code("_lcode") == 2;
            return std::string(dashed ? "LS(DASH,1,CHMGD)" : rule.line);
        }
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
        std::vector<std::string> names;
        for (const auto child : object.children) names.push_back(prefix_ + std::to_string(child));
        if (const auto found = equipment_.find(object.index); found != equipment_.end()) {
            for (const auto child : found->second) names.push_back(prefix_ + std::to_string(child));
        }
        if (names.empty()) return;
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
    std::unordered_map<std::uint16_t, std::vector<std::uint16_t>> equipment_; // By the object that carries it.
    std::unordered_map<std::uint16_t, std::uint16_t> places_; // The point of that object, by the equipment.
    std::unordered_set<std::string> areaNames_;
};

void Converter::convert(char part, const Cell& cell) {
    result_.rejected += cell.rejectedObjects;
    Part(*this, part, cell).convert();
}

} // namespace chart::cm93
