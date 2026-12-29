/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/query.hpp"
#include "charts/spatial_metadata.hpp"

#include <ogr_geometry.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace chart {

using namespace feature_store_detail;

namespace {

constexpr double radians = std::numbers::pi / 180;
constexpr double earthRadiusMetres = 6371008.8;
constexpr double halfWorldMetres = earthRadiusMetres * std::numbers::pi;

// Fewer records of the wanted classes than this are read one by one. More of
// them are looked up around the origin, in circles that grow.
constexpr sqlite3_int64 fewRecords = 4000;
constexpr double firstCircleMetres = 5 * 1852;

// How well a name fits. Streets, sections of a dredged channel and the like follow after the rest.
enum Rank { wholeName, partOfName, otherName, aside };
constexpr std::array<std::string_view, 5> minor{"AdministrationArea", "Building", "DredgedArea", "Railway", "Road"};

struct Candidate {
    int rank;
    double atLeast; // Metres. The object is no closer.
    sqlite3_int64 id;
    bool operator<(const Candidate& other) const {
        return std::tie(rank, atLeast, id) < std::tie(other.rank, other.atLeast, other.id);
    }
};

bool nearer(const ObjectMatch& a, const ObjectMatch& b) {
    return std::tie(a.feature.rank, a.distanceMetres, a.feature.source, a.feature.member, a.feature.sourceId) <
           std::tie(b.feature.rank, b.distanceMetres, b.feature.source, b.feature.member, b.feature.sourceId);
}

// On a sphere, from a position to the closest place in a box.
double distanceToBox(double lon, double lat, const FeatureQueryExtent& box) {
    const auto metres = [&](double dLon, double other) {
        const auto x = std::sin(dLon * radians / 2), y = std::sin((other - lat) * radians / 2);
        const auto h = y * y + std::cos(lat * radians) * std::cos(other * radians) * x * x;
        return 2 * earthRadiusMetres * std::asin(std::sqrt(std::clamp(h, 0., 1.)));
    };
    const auto width = box.east - box.west;
    if (width >= 180) return 0; // It may wrap around the date line.
    const auto fromWest = std::remainder(lon - box.west - width / 2, 360) + width / 2;
    if (fromWest >= 0 && fromWest <= width) return metres(0, std::clamp(lat, box.south, box.north));
    double closest = halfWorldMetres;
    for (const auto side : {fromWest, fromWest - width}) {
        // Both corners, and the foot of the perpendicular on that meridian.
        const auto foot = std::atan2(std::tan(lat * radians), std::cos(side * radians)) / radians;
        for (const auto y : {box.south, box.north, std::clamp(foot, box.south, box.north)})
            closest = std::min(closest, metres(side, y));
    }
    return closest;
}

// The part of a planar geometry that is closest to a position.
class Closest {
public:
    Closest(const OGRGeometry& geometry, double x, double y) : fromX_(x), fromY_(y) { visit(geometry); }
    [[nodiscard]] bool found() const { return std::isfinite(squared_); }
    [[nodiscard]] double distance() const { return std::sqrt(squared_); }
    [[nodiscard]] double x() const { return x_; }
    [[nodiscard]] double y() const { return y_; }

private:
    void take(double x, double y) {
        const auto squared = (x - fromX_) * (x - fromX_) + (y - fromY_) * (y - fromY_);
        if (squared < squared_) std::tie(squared_, x_, y_) = std::tuple{squared, x, y};
    }
    // Returns whether a ring goes around the position.
    bool line(const OGRSimpleCurve& curve) {
        bool around = false;
        const int count = curve.getNumPoints();
        if (count == 1) take(curve.getX(0), curve.getY(0));
        for (int i = 1; i < count; ++i) {
            const double ax = curve.getX(i - 1), ay = curve.getY(i - 1), bx = curve.getX(i), by = curve.getY(i);
            const double dx = bx - ax, dy = by - ay, length = dx * dx + dy * dy;
            const double t = length > 0 ? std::clamp(((fromX_ - ax) * dx + (fromY_ - ay) * dy) / length, 0., 1.) : 0;
            take(ax + t * dx, ay + t * dy);
            if ((ay > fromY_) != (by > fromY_) && fromX_ < ax + (fromY_ - ay) / dy * dx) around = !around;
        }
        return around;
    }
    void visit(const OGRGeometry& geometry) {
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbPoint:
            if (!geometry.IsEmpty()) take(geometry.toPoint()->getX(), geometry.toPoint()->getY());
            break;
        case wkbLineString:
            line(*geometry.toSimpleCurve());
            break;
        case wkbPolygon: {
            const auto& polygon = *geometry.toPolygon();
            const auto* shell = polygon.getExteriorRing();
            if (!shell) break;
            bool inside = line(*shell);
            for (int i = 0; i < polygon.getNumInteriorRings(); ++i)
                if (line(*polygon.getInteriorRing(i))) inside = false;
            if (inside) take(fromX_, fromY_);
            break;
        }
        case wkbMultiPoint:
        case wkbMultiLineString:
        case wkbMultiPolygon:
        case wkbGeometryCollection:
            for (const auto* part : *geometry.toGeometryCollection()) visit(*part);
            break;
        default:
            if (geometry.hasCurveGeometry())
                if (const std::unique_ptr<OGRGeometry> lines(geometry.getLinearGeometry()); lines && !lines->hasCurveGeometry())
                    visit(*lines);
        }
    }

    double fromX_, fromY_, x_{}, y_{}, squared_{std::numeric_limits<double>::infinity()};
};

// A plane around the origin that keeps distances and bearings from there.
class LocalPlane {
public:
    LocalPlane(double lon, double lat) {
        OGRSpatialReference wgs84;
        wgs84.SetWellKnownGeogCS("WGS84");
        wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
        OGRSpatialReference plane(wgs84);
        plane.SetAE(lat, lon, 0, 0);
        to_.reset(OGRCreateCoordinateTransformation(&wgs84, &plane));
        from_.reset(OGRCreateCoordinateTransformation(&plane, &wgs84));
        if (!to_ || !from_) throw std::runtime_error("Cannot create the projection for an object search");
    }
    bool project(OGRGeometry& geometry) const { return geometry.transform(to_.get()) == OGRERR_NONE; }
    bool restore(double& x, double& y) const { return from_->Transform(1, &x, &y); }

private:
    struct Destroy {
        void operator()(OGRCoordinateTransformation* it) const { OCTDestroyCoordinateTransformation(it); }
    };
    std::unique_ptr<OGRCoordinateTransformation, Destroy> to_, from_;
};

bool wordCharacter(unsigned char c) { return c >= 0x80 || std::isalnum(c); }

// The words as FTS5 finds them in names, which ignores case and accents.
class NameQuery {
public:
    explicit NameQuery(std::string_view text) {
        for (std::size_t i = 0, end; i < text.size(); i = end) {
            for (end = i; end < text.size() && wordCharacter(text[end]);) ++end;
            if (end > i) words_.push_back('"' + std::string(text.substr(i, end - i)) + '"');
            else ++end;
        }
        if (words_.size() > 12) words_.resize(12);
        tokens_ = tokens(text);
    }
    [[nodiscard]] bool empty() const { return words_.empty(); }
    [[nodiscard]] std::string main() const { return "name : (" + join(" AND ") + ")"; }
    // Names that start with the complete words.
    [[nodiscard]] std::string start() const {
        std::string text;
        for (const auto& word : words_) text += (text.empty() ? "" : " + ") + word;
        return "name : ^ " + text;
    }
    // Attributes hold names in more languages, right after their code.
    [[nodiscard]] std::string others() const {
        const auto words = join(" ");
        return "attributes : NEAR(\"nobjnm\" " + words + ", 8) OR attributes : NEAR(\"name\" " + words + ", 8)";
    }
    // Of a name with that start.
    [[nodiscard]] bool whole(std::string_view name) const { return tokens(name) == tokens_; }

private:
    static std::size_t tokens(std::string_view text) {
        std::size_t count = 0;
        bool word = false;
        for (const unsigned char c : text) {
            count += !word && wordCharacter(c);
            word = wordCharacter(c);
        }
        return count;
    }
    [[nodiscard]] std::string join(std::string_view between) const {
        std::string text;
        for (const auto& word : words_) (text += text.empty() ? "" : between) += word + " *";
        return text;
    }
    std::vector<std::string> words_;
    std::size_t tokens_{};
};

// NEAR also finds words that only stand close to a name, or in two of them. This
// asks FTS5 itself whether a text has them all.
class OneName {
public:
    explicit OneName(const NameQuery& query)
        : db_(sqlite::open(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)), words_(query.main()) {
        sqlite::execute(db_.get(), "CREATE VIRTUAL TABLE one USING fts5(name)");
        put_.emplace(db_.get(), "REPLACE INTO one(rowid, name) VALUES(1, ?1)");
        match_.emplace(db_.get(), "SELECT 1 FROM one WHERE one MATCH ?1");
    }
    [[nodiscard]] bool fits(std::string_view text) const {
        put_->bind(1, text);
        put_->run();
        match_->bind(1, words_);
        const bool found = match_->row();
        match_->reset();
        return found;
    }

private:
    sqlite::Connection db_;
    std::string words_;
    std::optional<sqlite::Statement> put_, match_;
};

bool nameCode(std::string_view code) {
    if (code == "NOBJNM") return true;
    std::string lower(code);
    for (char& c : lower) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return lower.find("name") != std::string::npos && !lower.ends_with("language") && !lower.ends_with("nameusage");
}

bool sameLetters(char a, char b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 'a' - 'A') : c; };
    return lower(a) == lower(b);
}

bool listed(const std::vector<FeatureAttribute>& attributes, const FeatureKind& kind) {
    const auto* value = featureAttribute(attributes, kind.attribute);
    if (!value) return false;
    const auto text = attributeText(*value);
    for (std::size_t i = 0; i <= text.size();) {
        const auto end = std::min(text.find(',', i), text.size());
        if (std::ranges::find(kind.values, std::string_view(text).substr(i, end - i)) != kind.values.end()) return true;
        i = end + 1;
    }
    return false;
}

// The store keeps whole numbers without a fraction.
std::optional<double> measured(const std::vector<FeatureAttribute>& attributes, std::string_view code, std::string_view units) {
    const auto* value = featureAttribute(attributes, code);
    if (!value) return {};
    if (const auto* number = std::get_if<double>(value)) return chartMetres(*number, units);
    if (const auto* number = std::get_if<std::int64_t>(value)) return chartMetres(double(*number), units);
    return {};
}

std::size_t oneMore(std::size_t limit) { return limit + (limit != std::numeric_limits<std::size_t>::max()); }

ObjectMatches limited(std::vector<ObjectMatch> list, std::size_t limit) {
    const bool more = list.size() > limit;
    if (more) list.erase(list.begin() + std::ptrdiff_t(limit), list.end());
    return {std::move(list), more};
}

// Reads the candidates of one physical store, the most promising ones first.
class ObjectReader {
public:
    ObjectReader(sqlite3* db, StoredForms& forms, const ObjectSearch& query, std::stop_token stop)
        : db_(db), forms_(forms), query_(query), wanted_(oneMore(query.limit)), name_(query.name), stop_(stop), plane_(query.longitude, query.latitude),
          record_(db, "SELECT " + std::string(summaries) +
              ", coalesce(f.payload,p.payload), d.extensions, f.workspace, f.geometry, f.wkb_bytes"
              ", CASE WHEN f.wkb_bytes < 0 THEN p.geometry END, f.dataset_id, f.ordinal, d.compilation_scale, d.depth_units, d.elevation_units" +
              std::string(features) +
              " LEFT JOIN dataset_record p ON p.id=f.owner AND p.dataset_id=f.dataset_id AND p.ordinal=f.ordinal-1"
              " WHERE f.id=?1") {
        for (const auto& kind : query.kinds)
            if (std::ranges::find(types_, kind.type) == types_.end()) types_.push_back(kind.type);
        if (types_.size() > 200) throw std::invalid_argument("Too many classes in an object search");
    }

    ObjectMatches run() {
        const double reach = std::min(query_.radiusMetres.value_or(halfWorldMetres), halfWorldMetres);
        if (!name_.empty()) {
            byName(name_.main(), false, reach);
            take(reach);
            // The other names of an object rank behind every main name.
            if (matches_.size() < wanted_) {
                byName(name_.others(), true, reach);
                take(reach);
            }
        } else if (!types_.empty() && few()) {
            byKind(reach);
            take(reach);
        } else {
            for (double radius = std::min(firstCircleMetres, reach);; radius = std::min(radius * 4, reach)) {
                around(radius);
                matches_.clear();
                take(radius);
                if (radius >= reach || matches_.size() >= wanted_) break;
            }
        }
        std::ranges::sort(matches_, nearer);
        return limited(std::move(matches_), query_.limit);
    }

private:
    static constexpr int firstType = 10;
    // The numbered outline of a clipped area only repeats that area.
    static constexpr std::string_view shown =
        " f.name IS NOT NULL AND f.record_kind=0 AND f.source_type<>?5 AND +f.dataset_id IN (SELECT id FROM visible_dataset)";

    [[nodiscard]] std::string typeList() const {
        std::string list;
        for (std::size_t i = 0; i < types_.size(); ++i) list += (i ? ",?" : "?") + std::to_string(firstType + i);
        return "(" + list + ")";
    }
    [[nodiscard]] std::string typeFilter() const {
        return types_.empty() ? "" : " AND (f.type IN " + typeList() + " OR f.source_type IN " + typeList() + ")";
    }
    void bindTypes(const Statement& rows) const {
        for (std::size_t i = 0; i < types_.size(); ++i) rows.bindSymbol(firstType + int(i), types_[i]);
    }

    [[nodiscard]] bool few() const {
        sqlite3_int64 total = 0;
        for (const auto* column : {"type", "source_type"}) {
            const Statement count(db_, "SELECT count(*) FROM (SELECT 1 FROM dataset_record WHERE " + std::string(column) +
                " IN " + typeList() + " AND name IS NOT NULL LIMIT " + std::to_string(fewRecords) + ")");
            bindTypes(count);
            if (count.row()) total += count.integer(0);
        }
        return total < fewRecords;
    }

    void add(const Statement& rows, int rank, double reach) {
        double distance = 0;
        if (!rows.null(1)) {
            const FeatureQueryExtent box{rows.exact(1), rows.exact(2), rows.exact(3), rows.exact(4)};
            // The sphere can be longer than the ellipsoid by half a percent.
            if (validExtent(box) && box.west <= box.east)
                distance = distanceToBox(query_.longitude, query_.latitude, box) * .99;
        }
        if (distance <= reach) candidates_.push_back({rank, distance, rows.integer(0)});
    }

    void byName(const std::string& expression, bool others, double reach) {
        std::unordered_set<sqlite3_int64> start;
        if (!others) {
            const Statement rows(db_, "SELECT rowid FROM feature_text WHERE feature_text MATCH ?1");
            rows.bind(1, name_.start());
            while (rows.row()) start.insert(rows.integer(0));
        }
        const Statement rows(db_, "SELECT f.id, f.west, f.south, f.east, f.north, f.name, f.type"
            " FROM feature_text t CROSS JOIN dataset_record f ON f.id=t.rowid WHERE feature_text MATCH ?6 AND" +
            std::string(shown) + typeFilter());
        rows.bindSymbol(5, "osea:boundary");
        rows.bind(6, expression);
        bindTypes(rows);
        while (rows.row()) {
            const auto id = rows.integer(0);
            if (!byName_.insert(id).second) continue;
            int rank = others ? otherName : partOfName;
            if (start.contains(id) && name_.whole(rows.textView(5))) rank = wholeName;
            if (types_.empty() && std::ranges::find(minor, rows.symbolView(6)) != minor.end()) rank += aside;
            add(rows, rank, reach);
        }
    }

    void byKind(double reach) {
        const auto ids = [&](std::string_view column) {
            return "SELECT id FROM dataset_record WHERE " + std::string(column) + " IN " + typeList() + " AND name IS NOT NULL";
        };
        const Statement rows(db_, "SELECT f.id, f.west, f.south, f.east, f.north FROM (" + ids("type") + " UNION " +
            ids("source_type") + ") c CROSS JOIN dataset_record f ON f.id=c.id WHERE" + std::string(shown));
        rows.bindSymbol(5, "osea:boundary");
        bindTypes(rows);
        while (rows.row()) add(rows, 0, reach);
    }

    void around(double radius) {
        const auto extent = searchExtent(query_.longitude, query_.latitude, radius);
        const Statement rows(db_, "SELECT f.id, f.west, f.south, f.east, f.north FROM feature_extent e"
            " CROSS JOIN dataset_record f ON f.id=e.id WHERE e.north>=?1 AND e.south<=?2 AND " +
            std::string(extent.west <= extent.east ? "((e.east>=?3 AND e.west<=?4) OR e.east-e.west>180)"
                                                   : "(e.east>=?3 OR e.west<=?4 OR e.east-e.west>180)") +
            " AND" + std::string(shown) + typeFilter());
        rows.bind(1, extent.south);
        rows.bind(2, extent.north);
        rows.bind(3, extent.west);
        rows.bind(4, extent.east);
        rows.bindSymbol(5, "osea:boundary");
        bindTypes(rows);
        while (rows.row()) add(rows, 0, radius);
    }

    // A geometry only has to be read while it may still beat the worst match.
    void take(double reach) {
        auto candidates = std::exchange(candidates_, {});
        std::sort(candidates.begin(), candidates.end());
        std::ranges::make_heap(matches_, nearer);
        for (const auto& candidate : candidates) {
            checkStop(stop_);
            if (matches_.size() >= wanted_ && std::pair(double(candidate.rank), candidate.atLeast) >=
                    std::pair(matches_.front().feature.rank, matches_.front().distanceMetres)) break;
            auto match = read(candidate, reach);
            if (!match) continue;
            if (matches_.size() >= wanted_) {
                if (!nearer(*match, matches_.front())) continue;
                std::ranges::pop_heap(matches_, nearer);
                matches_.pop_back();
            }
            matches_.push_back(std::move(*match));
            std::ranges::push_heap(matches_, nearer);
        }
    }

    std::optional<ObjectMatch> read(const Candidate& candidate, double reach) {
        record_.reset();
        record_.bind(1, candidate.id);
        if (!record_.row()) return {};
        const auto shape = readGeometry(forms_.geometry(record_, 15, 16, 17, 18, 19));
        if (!shape || shape->IsEmpty() || !plane_.project(*shape)) return {};
        const Closest closest(*shape, 0, 0);
        if (!closest.found() || closest.distance() > reach) return {};

        ObjectMatch match;
        match.feature = summary(record_);
        match.feature.rank = candidate.rank;
        match.distanceMetres = closest.distance();
        if (match.distanceMetres > 1)
            match.bearing = std::fmod(std::atan2(closest.x(), closest.y()) / radians + 360, 360);
        OGREnvelope box;
        shape->getEnvelope(&box);
        const Closest middle(*shape, (box.MinX + box.MaxX) / 2, (box.MinY + box.MaxY) / 2);
        match.longitude = middle.x();
        match.latitude = middle.y();
        if (!plane_.restore(match.longitude, match.latitude)) return {};
        const auto scale = record_.integer(20);
        match.compilationScale = scale > 0 && scale <= std::numeric_limits<unsigned>::max() ? unsigned(scale) : 0;

        ChartFeature model;
        auto dataset = datasets_.find(record_.integer(18));
        if (dataset == datasets_.end()) {
            const auto bytes = record_.bytes(13);
            dataset = datasets_.emplace(record_.integer(18), std::make_unique<Dictionary>(bytes)).first;
        }
        decodeFields(model, record_.bytes(12), dataset->second->view, record_.integer(14), forms_);
        if (!wantedValues(match.feature, model)) return {};
        if (candidate.rank % aside == otherName) {
            const auto found = alternative(match.feature.name, model);
            if (!found) return {};
            match.otherName = *found;
        }
        // The crosswalk of S-57 leaves the group of a light behind.
        if (const auto* group = featureAttribute(model.sourceAttributes, "SIGGRP");
            group && std::ranges::none_of(model.attributes, [](const auto& a) { return a.code.text().find("signalGroup") != std::string::npos; }))
            model.attributes.emplace_back("rhythmOfLight.signalGroup", attributeText(*group));
        const auto heights = record_.symbolView(22);
        match.heightMetres = measured(model.attributes, "height", heights);
        for (const auto* code : {"verticalClearanceSafe.verticalClearanceValue", "verticalClearanceFixed.verticalClearanceValue",
                                 "verticalClearanceClosed.verticalClearanceValue"})
            if (const auto metres = measured(model.attributes, code, heights);
                metres && (!match.clearanceMetres || *metres < *match.clearanceMetres)) match.clearanceMetres = metres;
        match.depthMetres = measured(model.attributes, "valueOfSounding", record_.symbolView(21));
        match.attributes = std::move(model.attributes);
        return match;
    }

    [[nodiscard]] bool wantedValues(const FeatureSearchResult& feature, const ChartFeature& model) const {
        return query_.kinds.empty() || std::ranges::any_of(query_.kinds, [&](const FeatureKind& kind) {
            return (kind.type == feature.type || kind.type == feature.sourceType) &&
                (kind.values.empty() || listed(model.attributes, kind) || listed(model.sourceAttributes, kind));
        });
    }

    [[nodiscard]] std::optional<std::string> alternative(std::string_view main, const ChartFeature& model) {
        if (!oneName_) oneName_.emplace(name_);
        const auto fits = [&](const std::string& text) { return text != main && oneName_->fits(text); };
        for (const auto* attributes : {&model.attributes, &model.sourceAttributes}) {
            for (const auto& attribute : *attributes) {
                if (!nameCode(attribute.code)) continue;
                if (const auto* text = std::get_if<std::string>(&attribute.value()); text && fits(*text)) return *text;
                if (const auto* texts = std::get_if<std::vector<std::string>>(&attribute.value()))
                    if (const auto found = std::ranges::find_if(*texts, fits); found != texts->end()) return *found;
            }
        }
        return {};
    }

    // The dictionary of a dataset, which its records refer to.
    struct Dictionary {
        explicit Dictionary(feature_store_detail::View source) : bytes(source.begin(), source.end()), view(bytes) {}
        std::vector<std::uint8_t> bytes;
        ExtensionView view;
    };

    sqlite3* db_;
    StoredForms& forms_;
    const ObjectSearch& query_;
    std::size_t wanted_; // One beyond the limit tells whether there are more.
    NameQuery name_;
    std::optional<OneName> oneName_;
    std::stop_token stop_;
    LocalPlane plane_;
    Statement record_;
    std::vector<std::string> types_;
    std::vector<Candidate> candidates_;
    std::unordered_set<sqlite3_int64> byName_;
    std::vector<ObjectMatch> matches_;
    std::unordered_map<sqlite3_int64, std::unique_ptr<Dictionary>> datasets_;
};

// S-101 splits lights by the way they shine. On the water each is a light. Charts
// also differ in what they call a piece of land or water.
std::string_view family(const FeatureSearchResult& feature) {
    const std::string_view type = feature.type.empty() ? feature.sourceType : feature.type;
    if (type == "LightAllAround" || type == "LightSectored" || type == "LightAirObstruction" || type == "LightFogDetector")
        return "Light";
    if (type == "LandArea" || type == "LandRegion") return "Land";
    if (type == "SeaAreaNamedWaterArea" || type == "River" || type == "Lake" || type == "Canal") return "Water";
    return type;
}

bool sameName(std::string_view a, std::string_view b) { return std::ranges::equal(a, b, sameLetters); }

double metresBetween(const ObjectMatch& a, const ObjectMatch& b) {
    return distanceToBox(a.longitude, a.latitude, {b.longitude, b.latitude, b.longitude, b.latitude});
}

bool isPoint(const ObjectMatch& a) {
    return !a.feature.extent || (a.feature.extent->west == a.feature.extent->east && a.feature.extent->south == a.feature.extent->north);
}

// The name of a stretch of water or land, which charts write where it fits.
bool isRegion(const ObjectMatch& a) {
    static constexpr std::array<std::string_view, 9> regions{"SeaAreaNamedWaterArea", "LandRegion", "LandArea", "BuiltUpArea",
        "River", "Lake", "Canal", "Fairway", "DredgedArea"};
    return std::ranges::find(regions, std::string_view(a.feature.type)) != std::end(regions);
}

double overlap(double lowA, double highA, double lowB, double highB) {
    const auto smaller = std::min(highA - lowA, highB - lowB), both = std::min(highA, highB) - std::max(lowA, lowB);
    return smaller > 0 ? both / smaller : both >= 0 ? 1. : 0.;
}

bool sameWater(const ObjectMatch& a, const ObjectMatch& b) {
    if (!a.feature.extent || !b.feature.extent || isPoint(a) || isPoint(b)) return false;
    const auto &p = *a.feature.extent, &q = *b.feature.extent;
    return overlap(p.west, p.east, q.west, q.east) > .7 && overlap(p.south, p.north, q.south, q.north) > .7;
}

bool within(double metres, const FeatureQueryExtent& p, const FeatureQueryExtent& q) {
    const double y = metres / (earthRadiusMetres * radians);
    const double x = y / std::max(.05, std::cos(std::min(std::abs(p.south), std::abs(p.north)) * radians));
    return p.west - x <= q.east && q.west - x <= p.east && p.south - y <= q.north && q.south - y <= p.north;
}

// Charts of different scales place an object a little differently, and split an
// area where they meet.
bool sameObject(const ObjectMatch& a, const ObjectMatch& b) {
    constexpr double samePlace = 60, adjoining = 500;
    const bool named = !a.feature.name.empty() && !b.feature.name.empty();
    if (named && !sameName(a.feature.name, b.feature.name)) return false;
    // An anchorage or a harbor often comes with the name of its water.
    if (family(a.feature) != family(b.feature)) return named && (isRegion(a) || isRegion(b)) && sameWater(a, b);

    const bool sameChart = a.feature.cell == b.feature.cell;
    const bool spans = a.feature.type == "Bridge" || a.feature.type.starts_with("Span");
    // One chart shows two rocks as two, however close they are. Only the parts of a light share their place.
    if (sameChart && !named && !spans) return metresBetween(a, b) < 1;
    const double coarser = std::max(a.compilationScale, b.compilationScale);
    double tolerance = samePlace;
    // A millimeter on the coarser chart.
    if (!sameChart && a.compilationScale && b.compilationScale && a.compilationScale != b.compilationScale)
        tolerance = std::clamp(coarser * .001, samePlace, adjoining);
    if (metresBetween(a, b) <= tolerance) return true;
    if (!a.feature.extent || !b.feature.extent) return false;
    if (!named) return !sameChart && sameWater(a, b);
    // Charts write the name of a region where they have room for it.
    if (isRegion(a) && !sameChart)
        return within(std::clamp(coarser * .015, 4000., 20000.), *a.feature.extent, *b.feature.extent);
    // Two marks may share a number.
    return !(isPoint(a) && isPoint(b)) && within(adjoining, *a.feature.extent, *b.feature.extent);
}

void absorb(ObjectMatch& kept, ObjectMatch&& other) {
    if (family(kept.feature) != family(other.feature)) {
        // The name of a region says less than the object that carries it.
        const auto rank = std::min(kept.feature.rank, other.feature.rank);
        if (isRegion(kept) && (!isRegion(other) || family(kept.feature) == "Land" || family(kept.feature) == "Water")) std::swap(kept, other);
        kept.feature.rank = rank;
        return;
    }
    auto extent = kept.feature.extent;
    if (extent && other.feature.extent && !isPoint(kept) && !isPoint(other)) {
        const auto& more = *other.feature.extent;
        if (std::max(extent->east, more.east) - std::min(extent->west, more.west) < 180)
            extent = {std::min(extent->west, more.west), std::min(extent->south, more.south),
                      std::max(extent->east, more.east), std::max(extent->north, more.north)};
    }
    // The chart with the most detail knows best.
    const auto detail = [](const ObjectMatch& match) { return match.compilationScale ? match.compilationScale : ~0U; };
    // A point inside an area is only where its name goes.
    const bool label = isPoint(other) && !isPoint(kept) &&
        within(0, *kept.feature.extent, {other.longitude, other.latitude, other.longitude, other.latitude});
    if (detail(other) < detail(kept) && !label) {
        other.feature.rank = kept.feature.rank;
        if (other.distanceMetres > kept.distanceMetres && !isPoint(kept) && !isPoint(other))
            std::tie(other.distanceMetres, other.bearing) = std::tuple{kept.distanceMetres, kept.bearing};
        std::swap(kept, other);
    }
    if (kept.feature.name.empty()) kept.feature.name = std::move(other.feature.name);
    if (kept.otherName.empty() && !kept.feature.name.empty()) kept.otherName = std::move(other.otherName);
    if (!isPoint(kept)) kept.feature.extent = extent;
    // Of the parts of a bridge, the lowest one is worth knowing.
    if (other.clearanceMetres && (!kept.clearanceMetres || *other.clearanceMetres < *kept.clearanceMetres)) {
        kept.clearanceMetres = other.clearanceMetres;
        kept.attributes = std::move(other.attributes);
    }
}

} // namespace

ObjectMatches uniqueObjects(ObjectMatches found, std::size_t limit) {
    // First what is alike, then the names of regions with the objects that carry them.
    for (const bool alike : {true, false}) {
        std::ranges::sort(found.list, nearer);
        std::vector<ObjectMatch> list;
        for (auto& match : found.list) {
            const auto same = std::ranges::find_if(list, [&](const auto& kept) {
                return (family(kept.feature) == family(match.feature)) == alike && sameObject(kept, match);
            });
            if (same != list.end()) absorb(*same, std::move(match));
            else list.push_back(std::move(match));
        }
        found.list = std::move(list);
    }
    std::ranges::sort(found.list, nearer);
    auto result = limited(std::move(found.list), limit);
    result.more |= found.more;
    return result;
}

ObjectMatches mergeObjects(std::span<const std::optional<ObjectMatches>> parts) {
    ObjectMatches all;
    // What a store left out may be nearer than what another one found.
    const ObjectMatch* end = nullptr;
    for (const auto& part : parts) {
        if (!part) continue;
        if (part->more) {
            all.more = true;
            if (!part->list.empty() && (!end || nearer(part->list.back(), *end))) end = &part->list.back();
        }
    }
    for (const auto& part : parts)
        if (part) std::ranges::copy_if(part->list, std::back_inserter(all.list), [&](const auto& match) { return !end || !nearer(*end, match); });
    return all;
}

ObjectMatches FeatureStore::objects(const ObjectSearch& query, std::stop_token stop) const {
    if (!(std::abs(query.longitude) <= 180 && std::abs(query.latitude) <= 90) ||
        (query.radiusMetres && !(*query.radiusMetres > 0))) {
        throw std::invalid_argument("Invalid origin or radius of an object search");
    }
    if (!shards_.empty()) {
        std::atomic_bool more{};
        auto list = queryShards(shards_, oneMore(query.limit), [&](const FeatureStore& store) {
            auto found = store.objects(query, stop);
            if (found.more) more = true;
            return std::move(found.list);
        }, nearer);
        auto result = limited(std::move(list), query.limit);
        result.more |= more;
        return result;
    }
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead(stop);
    const sqlite::Progress progress(impl_->database.get(), 1024, stop);
    const StoredForms::EdgeScope edges(impl_->forms);
    return ObjectReader(impl_->database.get(), impl_->forms, query, stop).run();
}

} // namespace chart
