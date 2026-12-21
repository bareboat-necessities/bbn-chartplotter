/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "enc/enc.hpp"
#include "charts/chart_viewport.hpp"
#include "enc/enc_codes.hpp"
#include "enc/coverage_spool.hpp"
#include "enc/portrayal_sqlite.hpp"
#include "enc/enc_text.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/tile_spool.hpp"
#include "portrayal/portrayal.hpp"
#include "util/gdal_registration.hpp"

#include <cairo.h>
#include <cpl_string.h>
#include <gdal_priv.h>
#include <geos_c.h>
#include <ogrsf_frmts.h>
#include <sqlite3.h>

#include <array>
#include <charconv>
#include <compare>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace chart {
namespace {

using Color = std::uint32_t;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;

void checkStop(const std::stop_token& stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("ENC preprocessing canceled");
    }
}

constexpr Color outside = color(218, 226, 226);
constexpr Color covered = color(231, 237, 236);
constexpr Color landFill = color(206, 197, 138);
constexpr Color landDetail = color(176, 158, 86);
constexpr Color dockFill = color(167, 181, 178);
constexpr Color shore = color(97, 104, 102);
constexpr Color depthContour = color(106, 139, 164);
constexpr Color ink = color(25, 46, 56);
constexpr Color deep = color(158, 206, 252);
constexpr Color routeBoundary = color(116, 133, 147);
constexpr Color regulation = color(186, 93, 196);
constexpr Color purple = color(151, 47, 127);
constexpr Color danger = color(146, 44, 103);
constexpr double shallowContour = 2.0;

std::optional<double> number(const OGRFeature& feature, const char* field) {
    const int index = feature.GetFieldIndex(field);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return std::nullopt;
    }
    const double value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) ? std::optional{value} : std::nullopt;
}

Color depthColor(const OGRFeature& feature, double safetyContour) {
    auto depth = number(feature, "DRVAL1");
    if (!depth) {
        return covered;
    }
    if (*depth < 0) {
        return color(120, 183, 150);
    }
    if (*depth < shallowContour) {
        return color(130, 189, 255);
    }
    if (*depth < safetyContour) return color(145, 198, 250);
    return deep;
}

enum class Pass : std::uint32_t {
    coverage, depths, dredged, land, structures, contours, shoreline, routes,
    hazards, soundings, labels, aids, hazardSymbols, lights, signalLabels
};
static_assert(static_cast<std::uint32_t>(Pass::coverage) == coverageTileOrder);

enum class Mark {
    none, buoy, beacon, light, rock, wreck, obstruction, landmark, restricted,
    topmark, daymark, mooring, anchor, berth, pilot, fogSignal, radarBeacon,
    lightFloat, lightVessel
};

enum class LinePattern { solid, dashed, dotted, dashDot };

struct Style {
    Pass pass{Pass::routes};
    Color fill{};
    Color edge{};
    float width{1};
    Mark mark{Mark::none};
    bool details{};
    LinePattern pattern{LinePattern::solid};
};

bool renderedLayer(std::string_view name) {
    return !name.starts_with("M_") && name != "DSID" && name != "SOUNDG" && !name.starts_with('$');
}

Style styleFor(std::string_view name, const OGRFeature& feature, double safetyContour) {
    if (name == "DEPARE") {
        return {Pass::depths, depthColor(feature, safetyContour)};
    }
    if (name == "DRGARE") {
        return {Pass::dredged, depthColor(feature, safetyContour), depthContour, 1.0F, Mark::none, false, LinePattern::dashed};
    }
    if (name == "DEPCNT") {
        const auto depth = number(feature, "VALDCO");
        if (depth == safetyContour) return {Pass::contours, 0, ink, 2.2F};
        const bool shallow = depth == shallowContour;
        return {Pass::contours, 0, shallow ? shore : depthContour, shallow ? 1.15F : 0.85F};
    }
    if (name == "SLCONS") {
        const auto condition = number(feature, "CONDTN");
        const auto water = number(feature, "WATLEV");
        const auto category = number(feature, "CATSLC");
        const bool submerged = water && (*water == 3 || *water == 4);
        const bool awash = water && *water == 5;
        const bool incomplete = condition && (*condition == 1 || *condition == 2 || *condition == 5);
        const bool wharf = category && (*category == 6 || *category == 15 || *category == 16);
        const bool pier = category && (*category == 4 || *category == 5 || *category == 6 ||
                                      *category == 15 || *category == 16 || *category == 22);
        Color fill = pier ? dockFill : landFill;
        if (submerged || awash) {
            fill = color(152, 182, 203);
        }
        const auto pattern = awash ? LinePattern::dotted :
            submerged || incomplete ? LinePattern::dashed : LinePattern::solid;
        const float width = incomplete ? 1.0F : wharf && !submerged && !awash ? 3.0F : 1.6F;
        return {Pass::structures, fill, shore, width, Mark::none, false, pattern};
    }
    if (name.starts_with("BOY")) {
        return {.mark = Mark::buoy};
    }
    if (name.starts_with("BCN")) {
        return {.mark = Mark::beacon};
    }
    static const std::unordered_map<std::string_view, Style> styles{
        {"UNSARE", {Pass::depths, outside}},
        {"LNDARE", {Pass::land, landFill}},
        {"COALNE", {Pass::shoreline, 0, shore, 1.25F}},
        {"FLODOC", {Pass::structures, dockFill, shore, 1.5F}},
        {"PONTON", {Pass::structures, dockFill, shore, 1.5F, Mark::none, true}},
        {"DRYDOC", {Pass::structures, dockFill, shore, 1.5F}},
        {"DYKCON", {Pass::structures, landFill, shore}},
        {"DAMCON", {Pass::structures, landFill, shore}},
        {"CAUSWY", {Pass::structures, landFill, shore}},
        {"BRIDGE", {Pass::structures, 0, shore, 2.6F}},
        {"GATCON", {Pass::structures, dockFill, shore, 1.4F}},
        {"FORSTC", {Pass::structures, landDetail, shore, 1.2F, Mark::none, true}},
        {"HULKES", {Pass::structures, dockFill, shore, 1.2F}},
        {"SILTNK", {Pass::structures, landDetail, shore, 1.0F, Mark::none, true}},
        {"CONVYR", {Pass::structures, 0, shore, 1.2F, Mark::none, true}},
        {"TUNNEL", {Pass::structures, 0, routeBoundary, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"BUAARE", {Pass::structures, color(225, 201, 131), 0, 1, Mark::none, true}},
        {"BUISGL", {Pass::structures, landDetail, landDetail, 1, Mark::none, true}},
        {"LAKARE", {Pass::structures, deep, shore}},
        {"RIVERS", {Pass::structures, deep, shore}},
        {"CANALS", {Pass::structures, deep, shore}},
        {"DOCARE", {Pass::structures, deep, shore}},
        {"LOKBSN", {Pass::structures, deep, shore}},
        {"ROADWY", {Pass::structures, 0, landDetail, 1, Mark::none, true}},
        {"RAILWY", {Pass::structures, 0, landDetail, 1, Mark::none, true}},
        {"LNDMRK", {Pass::structures, landDetail, landDetail, 1, Mark::landmark, true}},
        {"OFSPLF", {Pass::structures, 0, shore, 1, Mark::landmark}},
        {"PILPNT", {.mark = Mark::pilot, .details = true}},
        {"FAIRWY", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, true, LinePattern::dashed}},
        {"NAVLNE", {Pass::routes, 0, shore, 1.4F, Mark::none, true, LinePattern::dashDot}},
        {"RECTRC", {Pass::routes, 0, shore, 1.4F, Mark::none, true, LinePattern::dashDot}},
        {"FERYRT", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, true, LinePattern::dotted}},
        {"TSSLPT", {Pass::routes, 0, purple}},
        {"TSSBND", {Pass::routes, 0, regulation, 1.3F, Mark::none, false, LinePattern::dashed}},
        {"TSSCRS", {Pass::routes, 0, purple}},
        {"TSSRON", {Pass::routes, 0, purple}},
        {"TSEZNE", {Pass::routes, 0, purple}},
        {"DWRTCL", {Pass::routes, 0, shore, 1.2F, Mark::none, false, LinePattern::dashDot}},
        {"DWRTPT", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, false, LinePattern::dashed}},
        {"RESARE", {Pass::routes, 0, regulation, 1.25F, Mark::restricted, true, LinePattern::dashDot}},
        {"ACHARE", {Pass::routes, 0, regulation, 1.25F, Mark::restricted, true, LinePattern::dashed}},
        {"CTNARE", {Pass::routes, 0, regulation, 1.1F, Mark::restricted, true, LinePattern::dashed}},
        {"SPLARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"AIRARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashDot}},
        {"DMPGRD", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"EXEZNE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"PRCARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"CBLARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashDot}},
        {"CBLOHD", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"CBLSUB", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"PIPARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashDot}},
        {"PIPOHD", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"PIPSOL", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"LIGHTS", {.mark = Mark::light}},
        {"LITFLT", {.mark = Mark::lightFloat}},
        {"LITVES", {.mark = Mark::lightVessel}},
        {"TOPMAR", {.mark = Mark::topmark}},
        {"DAYMAR", {.mark = Mark::daymark}},
        {"MORFAC", {.mark = Mark::mooring}},
        {"ACHBRT", {Pass::routes, 0, regulation, 1.1F, Mark::anchor, true, LinePattern::dashed}},
        {"BERTHS", {Pass::structures, 0, shore, 1.3F, Mark::berth, true}},
        {"FOGSIG", {.mark = Mark::fogSignal}},
        {"RTPBCN", {.mark = Mark::radarBeacon}},
        {"UWTROC", {Pass::hazards, 0, danger, 1.3F, Mark::rock}},
        {"WRECKS", {Pass::hazards, 0, danger, 1.3F, Mark::wreck}},
        {"OBSTRN", {Pass::hazards, 0, danger, 1.3F, Mark::obstruction}},
        {"FOULAR", {Pass::hazards, 0, danger, 1, Mark::obstruction}},
    };
    const auto style = styles.find(name);
    return style == styles.end() ? Style{} : style->second;
}

struct GeosContext {
    GEOSContextHandle_t handle{GEOS_init_r()};

    GeosContext() {
        if (!handle) {
            throw std::runtime_error("Cannot initialize the GEOS geometry engine");
        }
    }
    ~GeosContext() { GEOS_finish_r(handle); }
    GeosContext(const GeosContext&) = delete;
    GeosContext& operator=(const GeosContext&) = delete;
};

struct GeosDeleter {
    GEOSContextHandle_t handle;
    void operator()(GEOSGeometry* geometry) const { GEOSGeom_destroy_r(handle, geometry); }
};
using Shape = std::unique_ptr<GEOSGeometry, GeosDeleter>;

Point referenceCoordinates(GDALDataset& dataset, const std::stop_token& stop) {
    for (int index = -1; index < dataset.GetLayerCount(); ++index) {
        auto* layer = index == -1 ? dataset.GetLayerByName("M_COVR") : dataset.GetLayer(index);
        if (!layer || (index >= 0 && !renderedLayer(layer->GetName()) &&
                       std::string_view(layer->GetName()) != "SOUNDG")) {
            continue;
        }
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            const auto* geometry = feature->GetGeometryRef();
            if (!geometry || geometry->IsEmpty() ||
                (index == -1 && number(*feature, "CATCOV").value_or(1) != 1)) {
                continue;
            }
            OGREnvelope envelope;
            geometry->getEnvelope(&envelope);
            const double longitude = envelope.MaxX - envelope.MinX > 180 ? envelope.MaxX
                : (envelope.MinX + envelope.MaxX) * 0.5;
            const double latitude = (envelope.MinY + envelope.MaxY) * 0.5;
            if (std::isfinite(longitude) && std::isfinite(latitude)) {
                return {longitude, latitude};
            }
        }
    }
    throw std::runtime_error("The S-57 cell contains no geographic geometry");
}

std::uint32_t usageBand(const std::string& name, double intu) {
    if (intu >= 1 && intu <= 6) {
        return static_cast<std::uint32_t>(intu);
    }
    if (name.size() >= 3 && name[2] >= '1' && name[2] <= '6') {
        return static_cast<std::uint32_t>(name[2] - '0');
    }
    return 0;
}

constexpr std::array<double, 7> defaultScales{20'000, 3'000'000, 700'000, 180'000, 45'000, 15'000, 5'000};

constexpr std::array<std::string_view, 17> aidAssociationSources{
    "BOYLAT", "BOYCAR", "BOYISD", "BOYSAW", "BOYSPP", "BOYINB", "BCNLAT", "BCNCAR", "BCNISD", "BCNSAW",
    "BCNSPP", "LITFLT", "LITVES", "LNDMRK", "OFSPLF", "MORFAC", "TOPMAR"};

// Point classes that decide whether a mark stays over terrain as a buoy or
// a lighthouse. A lighthouse is a light on a landmark or building that is
// neither a buoy nor a beacon.
enum class ReliefAid : unsigned { floating, beacon, light, structure };

constexpr std::array<std::string_view, 17> reliefAidSources{
    "BOYLAT", "BOYCAR", "BOYISD", "BOYSAW", "BOYSPP", "BOYINB", "BCNLAT", "BCNCAR", "BCNISD", "BCNSAW",
    "BCNSPP", "LITFLT", "LITVES", "MORFAC", "LIGHTS", "LNDMRK", "BUISGL"};

std::optional<ReliefAid> reliefAid(std::string_view name, const OGRFeature& feature) {
    if (name.starts_with("BOY") || name == "LITFLT" || name == "LITVES") return ReliefAid::floating;
    if (name == "MORFAC") {
        const int index = enc_codes::fieldIndex(feature, "CATMOR");
        if (index >= 0 && feature.GetFieldAsInteger(index) == 7) return ReliefAid::floating;
        return std::nullopt;
    }
    if (name.starts_with("BCN")) return ReliefAid::beacon;
    if (name == "LIGHTS") return ReliefAid::light;
    if (name == "LNDMRK" || name == "BUISGL") return ReliefAid::structure;
    return std::nullopt;
}

constexpr unsigned reliefAidBit(ReliefAid aid) { return 1U << static_cast<unsigned>(aid); }

std::uint64_t longNameIdentity(std::string_view name) {
    if (name.size() != 16) return 0;
    std::uint64_t result{};
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), result, 16);
    return error == std::errc{} && end == name.data() + name.size() ? result : 0;
}

std::optional<Point> associationAnchor(const OGRGeometry* geometry) {
    if (!geometry || wkbFlatten(geometry->getGeometryType()) != wkbPoint || geometry->IsEmpty()) return {};
    const auto& point = *geometry->toPoint();
    if (!std::isfinite(point.getX()) || !std::isfinite(point.getY()) || std::abs(point.getY()) > 90) return {};
    return Point{point.getX(), point.getY()};
}

struct LabelCandidate {
    Point point;
    EncLabel label;
    double cutoff{};
    std::optional<Point> offset;
    bool geographic{};
    std::uint32_t sourceRecord{};
    std::uint64_t feature{};
    std::uint64_t parent{};
    std::uint32_t sourceScale{};
    bool majorGeographic{};
};

struct DepthObstacle {
    Point point;
    Bounds offsets;
    double cutoff{};
};

struct Sounding {
    Point point;
    std::optional<double> depth;
    double scaleLimit;
    bool uncertain;
    bool swept;
    double visibleCutoff{};
    std::uint32_t sourceRecord{};
    std::uint32_t sourceScale{};
    bool exceptionalShoal{};
};

// File-backed scratch tables keep ordered label and sounding passes exact.
// All casts to the R*Tree's float coordinates are used only for coarse
// searches. The final intersection uses the original double bounds.
class BasicPortrayalSpool {
    using Statement = portrayal_sqlite::Statement;

public:
    explicit BasicPortrayalSpool(const std::filesystem::path& directory, std::stop_token stop)
        : db_(directory / "basic-portrayal.sqlite", stop, schema()),
          label_(db_.get(), R"sql(
              INSERT INTO labels(x,y,text,priority,beside,kind,cutoff,geographic,sourceRecord,feature,parent,sourceScale,majorGeographic)
              VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)
              ON CONFLICT(x,y,text) WHERE kind<>0 DO UPDATE SET cutoff=max(cutoff,excluded.cutoff)
          )sql"),
          sounding_(db_.get(), "INSERT INTO soundings(x,y,depth,limitMpp,uncertain,swept,sourceRecord,sourceScale,exceptionalShoal)"
                               " VALUES(?,?,?,?,?,?,?,?,?)"),
          obstacle_(db_.get(), "INSERT INTO obstacles(x,y,w,s,e,n,cutoff) VALUES(?,?,?,?,?,?,?)"),
          obstacleIndex_(db_.get(), "INSERT INTO obstacleIndex VALUES(?1,?2,?2,?3,?3)"),
          buoy_(db_.get(), "INSERT OR IGNORE INTO buoys VALUES(?,?)"),
          support_(db_.get(), "INSERT INTO supports VALUES(?,?) ON CONFLICT(child) DO UPDATE SET "
                              "parent=CASE WHEN parent=excluded.parent THEN parent ELSE 0 END"),
          parent_(db_.get(), "SELECT parent FROM supports WHERE child=?"),
          supportBody_(db_.get(), "INSERT OR IGNORE INTO supportBodies VALUES(?,?,?,?)"),
          findSupportBody_(db_.get(), "SELECT payload FROM supportBodies WHERE feature=? AND x=? AND y=?"),
          aidAnchor_(db_.get(), "INSERT INTO aidAnchors VALUES(?,?,?,?) ON CONFLICT(x,y,topmark) "
                                "DO UPDATE SET feature=0"),
          colocatedBuoy_(db_.get(), R"sql(
              SELECT b.feature FROM aidAnchors AS m JOIN aidAnchors AS b USING(x,y)
              WHERE m.x=? AND m.y=? AND m.feature=? AND m.topmark=1 AND b.topmark=0
          )sql"),
          reliefAid_(db_.get(), "INSERT OR IGNORE INTO reliefAids VALUES(?,?,?)"),
          reliefAidKinds_(db_.get(), "SELECT kind FROM reliefAids WHERE x=? AND y=?"),
          labelOffset_(db_.get(), "INSERT INTO placedLabels VALUES(?,?,?)"),
          placedLabel_(db_.get(), "SELECT x,y FROM placedLabels WHERE id=?"),
          soundingCutoff_(db_.get(), "INSERT INTO admittedSoundings VALUES(?,?)"),
          admittedSounding_(db_.get(), "SELECT cutoff FROM admittedSoundings WHERE id=?"),
          putPoint_(db_.get(), "INSERT OR IGNORE INTO occupiedPoints VALUES(?,?,?,?)"),
          getPoint_(db_.get(), "SELECT x,y FROM occupiedPoints WHERE columnX=? AND columnY=?"),
          putBox_(db_.get(), "INSERT INTO occupiedBoxes(w,s,e,n) VALUES(?,?,?,?)"),
          boxIndex_(db_.get(), "INSERT INTO occupiedIndex VALUES(?,?,?,?,?)"),
          testBox_(db_.get(), R"sql(
              SELECT 1 FROM occupiedIndex AS r JOIN occupiedBoxes AS b ON r.id=b.id
              WHERE r.e>=?1 AND r.w<=?2 AND r.n>=?3 AND r.s<=?4
                AND b.e>=?1 AND b.w<=?2 AND b.n>=?3 AND b.s<=?4 LIMIT 1
          )sql"),
          // CROSS JOIN makes the spatial lookup drive the obstacle row fetches.
          nearbyObstacles_(db_.get(), R"sql(
              SELECT o.x,o.y,o.w,o.s,o.e,o.n,o.cutoff
              FROM obstacleIndex AS r CROSS JOIN obstacles AS o
              WHERE r.e>=?1 AND r.w<=?2 AND r.n>=?3 AND r.s<=?4
                AND o.id=r.id AND o.x BETWEEN ?1 AND ?2 AND o.y BETWEEN ?3 AND ?4
          )sql") {}

    void addLabel(const LabelCandidate& label) {
        label_.run(label.point.x, label.point.y, label.label.text, label.label.priority,
                   label.label.besideMark, static_cast<int>(label.label.kind), label.cutoff, label.geographic,
                   label.sourceRecord, label.feature, label.parent, label.sourceScale, label.majorGeographic);
    }

    void addSounding(const Sounding& sounding) {
        sounding_.run(sounding.point.x, sounding.point.y, sounding.depth, sounding.scaleLimit,
                      sounding.uncertain, sounding.swept, sounding.sourceRecord, sounding.sourceScale,
                      sounding.exceptionalShoal);
    }

    void addObstacle(const DepthObstacle& obstacle) {
        const auto [w, s, e, n] = obstacle.offsets;
        obstacle_.run(obstacle.point.x, obstacle.point.y, w, s, e, n, obstacle.cutoff);
        obstacleIndex_.run(sqlite3_last_insert_rowid(db_.get()), obstacle.point.x, obstacle.point.y);
        maxObstacle_.x = std::max({maxObstacle_.x, std::abs(w), std::abs(e)});
        maxObstacle_.y = std::max({maxObstacle_.y, std::abs(s), std::abs(n)});
    }

    [[nodiscard]] Point maxObstacle() const { return maxObstacle_; }

    bool firstBuoy(Point point) {
        buoy_.run(point.x, point.y);
        return sqlite3_changes(db_.get()) != 0;
    }

    void linkAid(std::uint64_t child, std::uint64_t parent) {
        if (!child || !parent || child == parent) return;
        support_.run(child, parent);
        hasSupports_ = true;
    }

    std::optional<std::uint64_t> aidSupport(std::uint64_t child) {
        if (!hasSupports_) return {};
        parent_.bind(child);
        if (!parent_.next()) return {};
        const auto parent = static_cast<std::uint64_t>(parent_.integer(0));
        parent_.next();
        return parent;
    }

    void recordSupportBody(Point anchor, const VisibilityMetadata& visibility) {
        supportBody_.run(visibility.feature, anchor.x, anchor.y,
            std::span(reinterpret_cast<const std::uint8_t*>(&visibility), sizeof(visibility)));
    }

    VisibilityMetadata supportBody(std::uint64_t feature, Point anchor) {
        if (!feature) return {};
        findSupportBody_.bind(feature, anchor.x, anchor.y);
        if (!findSupportBody_.next()) return {};
        const auto bytes = findSupportBody_.blob(0);
        VisibilityMetadata result{};
        if (bytes.size() != sizeof(result)) throw std::runtime_error("Invalid staged ENC support visibility");
        std::memcpy(&result, bytes.data(), sizeof(result));
        findSupportBody_.next();
        return result;
    }

    void recordAidAnchor(Point point, bool topmark, std::uint64_t feature) {
        aidAnchor_.run(point.x, point.y, topmark, feature);
    }

    std::uint64_t colocatedBuoy(Point point, std::uint64_t topmark) {
        colocatedBuoy_.bind(point.x, point.y, topmark);
        if (!colocatedBuoy_.next()) return 0;
        const auto parent = static_cast<std::uint64_t>(colocatedBuoy_.integer(0));
        colocatedBuoy_.next();
        return parent;
    }

    void recordReliefAid(Point point, ReliefAid aid) { reliefAid_.run(point.x, point.y, static_cast<int>(aid)); }

    unsigned reliefAids(Point point) {
        reliefAidKinds_.bind(point.x, point.y);
        unsigned aids = 0;
        while (reliefAidKinds_.next()) aids |= 1U << static_cast<unsigned>(reliefAidKinds_.integer(0));
        return aids;
    }

    [[nodiscard]] bool hasLabels() const {
        Statement query(db_.get(), "SELECT 1 FROM labels LIMIT 1");
        return query.next();
    }

    template<class Visit>
    void labels(Visit visit) {
        Statement query(db_.get(), "SELECT id,x,y,text,priority,beside,kind,cutoff,geographic,sourceRecord,"
                                   "feature,parent,sourceScale,majorGeographic "
                                   "FROM labels ORDER BY priority,id");
        while (query.next()) {
            LabelCandidate candidate{{query.real(1), query.real(2)},
                {query.text(3), static_cast<int>(query.integer(4)), 0, query.integer(5) != 0,
                 static_cast<EncLabelKind>(query.integer(6))}, query.real(7), {}, query.integer(8) != 0,
                static_cast<std::uint32_t>(query.integer(9)), static_cast<std::uint64_t>(query.integer(10)),
                static_cast<std::uint64_t>(query.integer(11)), static_cast<std::uint32_t>(query.integer(12)),
                query.integer(13) != 0};
            const auto id = query.integer(0);
            placedLabel_.bind(id);
            if (placedLabel_.next()) {
                candidate.offset = Point{placedLabel_.real(0), placedLabel_.real(1)};
                placedLabel_.next();
            }
            visit(id, std::move(candidate));
        }
    }

    void labelOffset(sqlite3_int64 id, Point offset) { labelOffset_.run(id, offset.x, offset.y); }

    [[nodiscard]] std::size_t soundingCount() const {
        Statement query(db_.get(), "SELECT count(*) FROM soundings");
        query.next();
        return static_cast<std::size_t>(query.integer(0));
    }

    template<class Visit>
    void soundings(Visit visit) {
        Statement query(db_.get(), "SELECT id,x,y,depth,limitMpp,uncertain,swept,sourceRecord,sourceScale,exceptionalShoal "
                                   "FROM soundings ORDER BY depth IS NULL, depth, x, y, id");
        while (query.next()) {
            const auto id = query.integer(0);
            double cutoff = 0;
            admittedSounding_.bind(id);
            if (admittedSounding_.next()) {
                cutoff = admittedSounding_.real(0);
                admittedSounding_.next();
            }
            visit(id, Sounding{{query.real(1), query.real(2)},
                query.isNull(3) ? std::nullopt : std::optional{query.real(3)},
                query.real(4), query.integer(5) != 0, query.integer(6) != 0, cutoff,
                static_cast<std::uint32_t>(query.integer(7)), static_cast<std::uint32_t>(query.integer(8)),
                query.integer(9) != 0});
        }
    }

    void soundingCutoff(sqlite3_int64 id, double cutoff) { soundingCutoff_.run(id, cutoff); }

    template<class Visit>
    void obstacles(Visit visit) const {
        Statement query(db_.get(), "SELECT x,y,w,s,e,n,cutoff FROM obstacles");
        while (query.next()) visit(readObstacle(query));
    }

    template<class Visit>
    bool anyObstacle(Bounds search, Visit matches) {
        nearbyObstacles_.bind(search.west, search.east, search.south, search.north);
        while (nearbyObstacles_.next()) {
            if (matches(readObstacle(nearbyObstacles_))) return true;
        }
        return false;
    }

    void clearPoints() { portrayal_sqlite::execute(db_.get(), "DELETE FROM occupiedPoints"); }

    void putPoint(std::int64_t x, std::int64_t y, Point point) { putPoint_.run(x, y, point.x, point.y); }

    std::optional<Point> pointAt(std::int64_t x, std::int64_t y) {
        getPoint_.bind(x, y);
        if (!getPoint_.next()) return std::nullopt;
        const Point point{getPoint_.real(0), getPoint_.real(1)};
        getPoint_.next();
        return point;
    }

    void clearBoxes() { portrayal_sqlite::execute(db_.get(), "DELETE FROM occupiedIndex; DELETE FROM occupiedBoxes"); }

    bool occupy(Bounds bounds, bool checkOverlap) {
        const auto [w, s, e, n] = bounds;
        if (checkOverlap) {
            testBox_.bind(w, e, s, n);
            const bool collision = testBox_.next();
            if (collision) {
                // Finish reading before changing the R*Tree.
                testBox_.next();
                return false;
            }
        }
        putBox_.run(w, s, e, n);
        boxIndex_.run(sqlite3_last_insert_rowid(db_.get()), w, e, s, n);
        return true;
    }

private:
    static DepthObstacle readObstacle(const Statement& row) {
        return {{row.real(0), row.real(1)}, {row.real(2), row.real(3), row.real(4), row.real(5)},
                row.real(6)};
    }

    static constexpr const char* schema() {
        return R"sql(
            BEGIN;
            CREATE TABLE labels(
                id INTEGER PRIMARY KEY, x REAL, y REAL, text TEXT, priority INTEGER, beside INTEGER, kind INTEGER,
                cutoff REAL, geographic INTEGER, sourceRecord INTEGER, feature INTEGER, parent INTEGER,
                sourceScale INTEGER, majorGeographic INTEGER
            );
            CREATE UNIQUE INDEX signalLabels ON labels(x,y,text) WHERE kind<>0;
            CREATE INDEX labelOrder ON labels(priority,id);
            CREATE TABLE placedLabels(id INTEGER PRIMARY KEY, x REAL, y REAL);
            CREATE TABLE soundings(
                id INTEGER PRIMARY KEY, x REAL, y REAL, depth REAL, limitMpp REAL, uncertain INTEGER, swept INTEGER,
                sourceRecord INTEGER, sourceScale INTEGER, exceptionalShoal INTEGER
            );
            CREATE INDEX soundingOrder ON soundings(depth IS NULL, depth, x, y, id);
            CREATE TABLE admittedSoundings(id INTEGER PRIMARY KEY, cutoff REAL);
            CREATE TABLE obstacles(id INTEGER PRIMARY KEY, x REAL, y REAL, w REAL, s REAL, e REAL, n REAL, cutoff REAL);
            CREATE VIRTUAL TABLE obstacleIndex USING rtree(id,w,e,s,n);
            CREATE TABLE buoys(x REAL, y REAL, PRIMARY KEY(x,y)) WITHOUT ROWID;
            CREATE TABLE supports(child INTEGER PRIMARY KEY, parent INTEGER) WITHOUT ROWID;
            CREATE TABLE supportBodies(feature INTEGER PRIMARY KEY, x REAL, y REAL, payload BLOB) WITHOUT ROWID;
            CREATE TABLE aidAnchors(x REAL, y REAL, topmark INTEGER, feature INTEGER,
                                    PRIMARY KEY(x,y,topmark)) WITHOUT ROWID;
            CREATE TABLE reliefAids(x REAL, y REAL, kind INTEGER, PRIMARY KEY(x,y,kind)) WITHOUT ROWID;
            CREATE TABLE occupiedPoints(columnX INTEGER, columnY INTEGER, x REAL, y REAL,
                                        PRIMARY KEY(columnX,columnY)) WITHOUT ROWID;
            CREATE TABLE occupiedBoxes(id INTEGER PRIMARY KEY, w REAL, s REAL, e REAL, n REAL);
            CREATE VIRTUAL TABLE occupiedIndex USING rtree(id,w,e,s,n);
        )sql";
    }

    portrayal_sqlite::Database db_;
    Point maxObstacle_{};
    bool hasSupports_{};
    Statement label_, sounding_, obstacle_, obstacleIndex_, buoy_, support_, parent_, supportBody_, findSupportBody_;
    Statement aidAnchor_, colocatedBuoy_, reliefAid_, reliefAidKinds_;
    Statement labelOffset_, placedLabel_, soundingCutoff_;
    Statement admittedSounding_;
    Statement putPoint_, getPoint_;
    Statement putBox_, boxIndex_, testBox_, nearbyObstacles_;
};

class MeshBuilder {
public:
    MeshBuilder(Chart chart, Point reference, std::stop_token stop, const std::filesystem::path& workspace,
                double safetyDepth, double safetyContour, bool inland, const TileSink& sink = {})
        : chart_(std::move(chart)), stop_(stop), safetyDepth_(safetyDepth), safetyContour_(safetyContour),
          inland_(inland), longitude_(reference.x),
          projectedPixel_(metresPerDisplayPixel / std::cos(std::clamp(reference.y, -maximumLatitude, maximumLatitude) *
                                          (std::numbers::pi / 180.0))),
          nativePixel_(projectedPixel_ *
              (chart_.compilationScale ? chart_.compilationScale : defaultScales[chart_.usageBand])),
          tileSize_(std::clamp(512 * nativePixel_, 1024.0, 128'000.0)), store_(workspace, stop), sink_(sink) {
        if (sink_) {
            tileSpool_.emplace(workspace, true);
            coverageSpool_.emplace(workspace, stop);
        }
    }

    void linkAid(std::uint64_t child, std::uint64_t parent) { store_.linkAid(child, parent); }

    void recordAidAnchor(std::string_view name, const OGRGeometry* geometry, std::uint64_t id) {
        if (const auto point = associationAnchor(geometry)) store_.recordAidAnchor(*point, name == "TOPMAR", id);
    }

    void recordReliefAid(std::string_view name, const OGRFeature& feature) {
        const auto aid = reliefAid(name, feature);
        const auto point = aid ? associationAnchor(feature.GetGeometryRef()) : std::nullopt;
        if (point) store_.recordReliefAid(*point, *aid);
    }

    void recordAidSupportBody(std::string_view name, const OGRFeature& feature, std::uint64_t id) {
        if (!id || styleFor(name, feature, safetyContour_).mark == Mark::none) return;
        const auto point = associationAnchor(feature.GetGeometryRef());
        if (!point) return;
        if (const auto anchor = project(point->x, point->y)) {
            store_.recordSupportBody(*anchor, pointVisibility(name, feature, id));
        }
    }

    void read(std::string_view name, const OGRFeature& feature, std::uint32_t sourceRecord) {
        selectFeature(sourceRecord);
        const auto* geometry = feature.GetGeometryRef();
        if (!geometry || geometry->IsEmpty()) {
            return;
        }
        if (name == "M_COVR") {
            gatherCoverage(*geometry, number(feature, "CATCOV").value_or(1));
            return;
        }
        const Style style = name == "SOUNDG" ? Style{} : styleFor(name, feature, safetyContour_);
        featureIdentity_ = featureLongName(feature);
        if (!featureIdentity_) featureIdentity_ = sourceRecord ? sourceRecord : ++anonymousFeature_;
        if (style.mark != Mark::none) markVisibility_ = pointVisibility(name, feature, featureIdentity_);
        if (name == "SOUNDG" || style.fill || style.edge || style.mark != Mark::none) {
            readGeometry(*geometry, name, feature, style);
        }
        if (name != "SOUNDG") {
            readLabel(name, *geometry, feature, style.mark != Mark::none);
        }
    }

    Chart finish() {
        checkStop(stop_);
        selectFeature(0);
        if (tileSpool_) {
            coverageSpool_->replay(8 * tileSize_, [&](GEOSContextHandle_t, const GEOSGeometry* geometry) {
                fill(geometry, Pass::coverage, covered, 0);
            });
        } else if (coverage_) {
            if (excluded_) {
                auto difference = shape(GEOSDifference_r(geos_.handle, coverage_.get(), excluded_.get()));
                if (!difference) {
                    throw std::runtime_error("Cannot combine the S-57 cell's coverage and exclusions");
                }
                coverage_ = std::move(difference);
            }
            fill(coverage_.get(), Pass::coverage, covered, 0);
        }
        drawSoundings();
        drawLabels();
        selectFeature(0);
        bool drew = false;
        if (tileSpool_) {
            while (!tiles_.empty()) spillTile(tiles_.begin());
            tileSpool_->replay([&](const Tile& tile) {
                chart_.bounds.merge(tile.bounds);
                sink_(tile);
                drew = true;
            }, stop_);
        } else {
            chart_.tiles.reserve(tiles_.size());
            for (auto& [key, tile] : tiles_) {
                checkStop(stop_);
                if (tile.vertices.empty()) continue;
                chart_.bounds.merge(tile.bounds);
                chart_.tiles.push_back(std::move(tile));
                drew = true;
            }
        }
        if (!drew) {
            throw std::runtime_error("The S-57 cell has no supported drawable features");
        }
        if (failedPolygons_) {
            std::clog << chart_.name << ": skipped " << failedPolygons_
                      << " area fills that GEOS could not triangulate\n";
        }
        return std::move(chart_);
    }

    static std::uint64_t featureLongName(const OGRFeature& feature) {
        const auto index = enc_codes::fieldIndex(feature, "LNAM");
        return index < 0 ? 0 : longNameIdentity(feature.GetFieldAsString(index));
    }

private:
    static std::uint32_t sourceScale(const OGRFeature& feature) {
        const auto denominator = number(feature, "SCAMIN").value_or(0);
        return denominator > 0 && denominator <= std::numeric_limits<std::uint32_t>::max()
            ? static_cast<std::uint32_t>(denominator) : 0;
    }

    VisibilityMetadata pointVisibility(std::string_view name, const OGRFeature& feature, std::uint64_t id) {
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
        if (hasCode(feature, "GRUP", 1)) {
            point.attributes.emplace_back("PORTRAYAL_DISPLAY_BASE", "1");
            point.attributes.emplace_back("PORTRAYAL_UNBOUNDED_BASE", "1");
        }
        auto visibility = classifyPointVisibility(point, static_cast<float>(chart_.compilationScale), chart_.usageBand, inland_);
        visibility.feature = id;
        if (name == "LIGHTS" || name == "TOPMAR" || name == "DAYMAR" || name == "FOGSIG" || name == "RTPBCN") {
            const auto parent = store_.aidSupport(id);
            visibility.parent = parent.value_or(0);
            if (name == "TOPMAR" && !parent) {
                if (const auto point = associationAnchor(feature.GetGeometryRef())) {
                    visibility.parent = store_.colocatedBuoy(*point, id);
                }
            }
            // Without a unique encoded or exactly coincident buoy, the topmark has no independent portrayal.
            if (name == "TOPMAR" && !visibility.parent) visibility.parent = std::numeric_limits<std::uint64_t>::max();
        }
        return visibility;
    }

    std::uint32_t nextLayoutGroup() {
        if (layoutGroup_ == std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("The S-57 cell has too many annotations for portrayal");
        }
        return ++layoutGroup_;
    }

    static void markAnnotation(Tile& tile, std::uint32_t group, std::uint32_t first, LayoutKind kind,
                               VisibilityMetadata visibility, float rank = 0, bool movable = false) {
        const auto count = static_cast<std::uint32_t>(tile.vertices.size()) - first;
        if (count != 0) tile.markLayout({group, first, count, rank, kind, movable, visibility});
    }

    std::optional<Point> labelAnchor(const OGRGeometry& geometry) {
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

    void readLabel(std::string_view name, const OGRGeometry& geometry, const OGRFeature& feature, bool hasBody) {
        auto label = encLabel(name, feature);
        if (!label) {
            return;
        }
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

    void drawLabels() {
        if (!store_.hasLabels()) return;
        constexpr std::array factors{2.0, 1.25, 0.8, 0.5, 0.32, 0.2, 0.12, 0.07};
        for (double factor : factors) {
            const double scale = std::max(0.025, factor * nativePixel_);
            store_.clearBoxes();
            const auto boundsAt = [scale](Point point, Bounds offsets) {
                return Bounds{point.x + offsets.west * scale, point.y + offsets.south * scale,
                              point.x + offsets.east * scale, point.y + offsets.north * scale};
            };
            const auto labelSize = [](const EncLabel& label) {
                const auto newline = label.text.find('\n');
                const auto glyphs = newline == std::string::npos ? label.text.size() :
                    std::max(newline, label.text.size() - newline - 1);
                return Point{std::clamp(4.0 * static_cast<double>(glyphs) + 3, 9.0, 77.0),
                             newline == std::string::npos ? 8.0 : 15.0};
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
                for (const auto& [x, y, length, alpha] : rasterizeEncLabel(candidate.label.text)) {
                    const double top = y + candidate.offset->y;
                    const double left = x + candidate.offset->x;
                    const double right = left + length;
                    const Color text = (ink & 0x00FFFFFFU) | (static_cast<Color>(alpha) << 24U);
                    quad(tile, candidate.point, candidate.point, {left, top}, {left, top - 1},
                         {right, top}, {right, top - 1}, text);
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

    struct TileKey {
        Pass pass;
        double limit;
        int x;
        int y;
        ChartLayer layer;
        SoundingUnit soundingUnit;
        auto operator<=>(const TileKey&) const = default;
    };
    std::optional<Point> project(double longitude, double latitude) const {
        if (!std::isfinite(longitude) || !std::isfinite(latitude) || std::abs(latitude) > 90) {
            return std::nullopt;
        }
        // Unwrap around a reference within this cell. The renderer can replicate
        // the resulting short projected interval at either side of the dateline.
        return mercator(longitude_ + std::remainder(longitude - longitude_, 360.0), latitude);
    }

    Shape shape(GEOSGeometry* geometry) const {
        return Shape(geometry, GeosDeleter{geos_.handle});
    }

    static double zoomLimit(double metersPerPixel) {
        return std::exp2(std::floor(std::log2(metersPerPixel)));
    }

    double scaleLimit(const OGRFeature& feature) const {
        const auto denominator = sourceScale(feature);
        return denominator > 0 ? denominator * projectedPixel_ : std::numeric_limits<double>::infinity();
    }

    double limit(const OGRFeature& feature, double nativeFactor) const {
        return std::min(zoomLimit(nativePixel_ * nativeFactor), scaleLimit(feature));
    }

    double geometryLimit(std::string_view name, const OGRFeature& feature, const Style& style) const {
        const auto contour = name == "DEPCNT" ? number(feature, "VALDCO") : std::nullopt;
        if (number(feature, "GRUP") == 1 || contour == safetyContour_ || contour == shallowContour) {
            return 0;
        }
        if (style.details) return limit(feature, 2);
        const auto cutoff = scaleLimit(feature);
        return std::isfinite(cutoff) ? cutoff : 0;
    }

    void spillTile(std::map<TileKey, Tile>::iterator entry) {
        checkStop(stop_);
        if (sourceTile_ == &entry->second) finishFeatureRange();
        if (!entry->second.vertices.empty()) tileSpool_->append(entry->second, entry->first.x, entry->first.y);
        tiles_.erase(entry);
    }

    Tile& tileFor(Pass pass, double cutoff, Point center, ChartLayer layer,
                  SoundingUnit unit = SoundingUnit::any) {
        const int x = static_cast<int>(std::floor(center.x / tileSize_));
        const int y = static_cast<int>(std::floor(center.y / tileSize_));
        const TileKey key{pass, cutoff, x, y, layer, unit};
        if (tileSpool_) {
            constexpr std::size_t workTiles = 24;
            constexpr std::size_t verticesPerChunk = 4096;
            auto entry = tiles_.find(key);
            if (entry != tiles_.end() && entry->second.vertices.size() >= verticesPerChunk) {
                spillTile(entry);
            } else if (entry == tiles_.end() && tiles_.size() == workTiles) {
                spillTile(tiles_.begin());
            }
        }
        auto [entry, created] = tiles_.try_emplace(key);
        auto& tile = entry->second;
        if (created) {
            tile.origin = {(x + 0.5) * tileSize_, (y + 0.5) * tileSize_};
            tile.order = static_cast<std::uint32_t>(pass);
            // Keep this coarse tile rejection conservative at a source scale boundary.
            const auto ground = cutoff * (metresPerDisplayPixel / projectedPixel_);
            const auto stored = static_cast<float>(ground);
            tile.maxMetersPerPixel = stored < ground ? std::nextafter(stored, std::numeric_limits<float>::infinity()) : stored;
            tile.layer = layer;
            tile.soundingUnit = unit;
        }
        if (sourceRecord_ && sourceTile_ != &tile) {
            finishFeatureRange();
            sourceTile_ = &tile;
            firstSourceVertex_ = static_cast<std::uint32_t>(tile.vertices.size());
        }
        return tile;
    }

    void finishFeatureRange() {
        if (sourceTile_) sourceTile_->markFeature(sourceRecord_, firstSourceVertex_, sourceDepth_);
        sourceTile_ = nullptr;
    }

    void selectFeature(std::uint32_t sourceRecord, float sourceDepth = 0) {
        finishFeatureRange();
        sourceRecord_ = sourceRecord;
        sourceDepth_ = sourceDepth;
    }

    static void append(Tile& tile, Point world, Point offset, Color color) {
        tile.bounds.include(world);
        tile.vertices.push_back({static_cast<float>(world.x - tile.origin.x),
                                 static_cast<float>(world.y - tile.origin.y),
                                 static_cast<float>(offset.x), static_cast<float>(offset.y), color});
    }

    static void quad(Tile& tile, Point start, Point end, Point a, Point b, Point c, Point d, Color color) {
        append(tile, start, a, color);
        append(tile, start, b, color);
        append(tile, end, c, color);
        append(tile, start, b, color);
        append(tile, end, d, color);
        append(tile, end, c, color);
    }

    void stroke(Point start, Point end, Pass pass, double cutoff, float width, Color color) {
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

    static std::span<const double> dashPattern(LinePattern pattern) {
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

    void patternedLine(const OGRLineString& ring, const Style& style, double cutoff,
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

    void line(const OGRLineString& ring, const Style& style, double cutoff) {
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

    bool projectRing(OGRPolygon& polygon, const OGRLinearRing& ring) const {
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

    Shape projectPolygon(const OGRPolygon& source) const {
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

    void gatherCoverage(const OGRGeometry& geometry, double category) {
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

    void fill(const GEOSGeometry* area, Pass pass, Color color, double cutoff, bool repair = true) {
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

    void addTriangles(const GEOSGeometry* geometry, Pass pass, Color color, double cutoff) {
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

    static void pixelTriangle(Tile& tile, Point point, Point a, Point b, Point c, Color color) {
        append(tile, point, a, color);
        append(tile, point, b, color);
        append(tile, point, c, color);
    }

    static void pixelBox(Tile& tile, Point point, double x, double y, double w, double h, Color color) {
        quad(tile, point, point, {x, y}, {x, y + h}, {x + w, y}, {x + w, y + h}, color);
    }

    static void pixelStroke(Tile& tile, Point point, Point a, Point b, double width, Color color) {
        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        const double length = std::hypot(dx, dy);
        const Point perpendicular{-dy * width * 0.5 / length, dx * width * 0.5 / length};
        quad(tile, point, point, {a.x + perpendicular.x, a.y + perpendicular.y},
             {a.x - perpendicular.x, a.y - perpendicular.y},
             {b.x + perpendicular.x, b.y + perpendicular.y},
             {b.x - perpendicular.x, b.y - perpendicular.y}, color);
    }

    struct DepthGlyph {
        struct InkRect {
            int x;
            int y;
            int width;
            int height;
            std::uint8_t alpha;
        };
        std::vector<InkRect> ink;
        int advance{};
    };

    struct DepthFont {
        std::array<DepthGlyph, 10> whole;
        std::array<DepthGlyph, 10> tenths;
        DepthGlyph unknown;
    };

    static const DepthFont& depthFont() {
        // Render each glyph once. The merged coverage rectangles preserve the
        // font's hinting and antialiasing in the existing cached Vulkan mesh.
        static const DepthFont font = [] {
            constexpr int size = 18;
            constexpr int originX = 2;
            constexpr int baseline = 14;
            const std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> surface(
                cairo_image_surface_create(CAIRO_FORMAT_A8, size, size), cairo_surface_destroy);
            const std::unique_ptr<cairo_t, decltype(&cairo_destroy)> context(
                cairo_create(surface.get()), cairo_destroy);
            const std::unique_ptr<cairo_font_options_t, decltype(&cairo_font_options_destroy)> options(
                cairo_font_options_create(), cairo_font_options_destroy);
            cairo_font_options_set_antialias(options.get(), CAIRO_ANTIALIAS_GRAY);
            cairo_font_options_set_hint_style(options.get(), CAIRO_HINT_STYLE_FULL);
            cairo_font_options_set_hint_metrics(options.get(), CAIRO_HINT_METRICS_ON);
            cairo_set_font_options(context.get(), options.get());
            cairo_select_font_face(context.get(), "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);

            auto makeGlyph = [&](char digit, double fontSize) {
                const char text[]{digit, '\0'};
                cairo_set_operator(context.get(), CAIRO_OPERATOR_CLEAR);
                cairo_paint(context.get());
                cairo_set_operator(context.get(), CAIRO_OPERATOR_OVER);
                cairo_set_source_rgba(context.get(), 1, 1, 1, 1);
                cairo_set_font_size(context.get(), fontSize);
                cairo_move_to(context.get(), originX, baseline);
                cairo_show_text(context.get(), text);
                cairo_text_extents_t extents{};
                cairo_text_extents(context.get(), text, &extents);
                if (cairo_status(context.get()) != CAIRO_STATUS_SUCCESS) {
                    throw std::runtime_error("Cannot rasterize depth sounding numerals");
                }
                cairo_surface_flush(surface.get());

                const auto* image = cairo_image_surface_get_data(surface.get());
                const int stride = cairo_image_surface_get_stride(surface.get());
                std::array<std::array<std::uint8_t, size>, size> pixels{};
                for (int y = 0; y < size; ++y) {
                    for (int x = 0; x < size; ++x) {
                        const int alpha = image[y * stride + x];
                        pixels[y][x] = static_cast<std::uint8_t>(std::min(255, (alpha + 15) / 32 * 32));
                    }
                }

                DepthGlyph glyph;
                glyph.advance = static_cast<int>(std::lround(extents.x_advance));
                for (int y = 0; y < size; ++y) {
                    for (int x = 0; x < size; ++x) {
                        const auto alpha = pixels[y][x];
                        if (alpha == 0) {
                            continue;
                        }
                        int right = x + 1;
                        while (right < size && pixels[y][right] == alpha) {
                            ++right;
                        }
                        int bottom = y + 1;
                        while (bottom < size &&
                               std::all_of(pixels[bottom].begin() + x, pixels[bottom].begin() + right,
                                           [alpha](auto value) { return value == alpha; })) {
                            ++bottom;
                        }
                        for (int row = y; row < bottom; ++row) {
                            std::fill(pixels[row].begin() + x, pixels[row].begin() + right, 0);
                        }
                        glyph.ink.push_back({x - originX, baseline - bottom, right - x, bottom - y, alpha});
                    }
                }
                return glyph;
            };

            DepthFont result;
            for (int digit = 0; digit < 10; ++digit) {
                result.whole[digit] = makeGlyph(static_cast<char>('0' + digit), 13);
                result.tenths[digit] = makeGlyph(static_cast<char>('0' + digit), 9);
            }
            result.unknown = makeGlyph('?', 13);
            return result;
        }();
        return font;
    }

    struct DepthDigits {
        std::array<char, 12> whole{};
        std::size_t count{};
        unsigned tenth{};
    };

    static std::optional<DepthDigits> depthDigits(double metres, SoundingUnit unit) {
        if (!std::isfinite(metres) || std::abs(metres) > 40'000) {
            return std::nullopt;
        }
        const auto depth = displaySoundingDepth(metres, unit);
        const int precision = depth < 31 ? 10 : 1;
        // Truncate toward the shoaler value. nextafter protects exact
        // decimal values from binary representation error.
        const auto scaled = static_cast<int>(std::floor(std::nextafter(
            depth * precision, std::numeric_limits<double>::infinity())));
        const int magnitude = std::abs(scaled);
        DepthDigits digits;
        const auto [end, error] = std::to_chars(digits.whole.data(), digits.whole.data() + digits.whole.size(),
                                                magnitude / precision);
        if (error != std::errc{}) {
            return std::nullopt;
        }
        digits.count = static_cast<std::size_t>(end - digits.whole.data());
        digits.tenth = static_cast<unsigned>(magnitude % precision);
        return digits;
    }

    static int depthDigitsWidth(const DepthDigits& digits) {
        const auto& font = depthFont();
        int width = digits.tenth != 0 ? font.tenths[digits.tenth].advance : 0;
        for (std::size_t i = 0; i < digits.count; ++i) {
            width += font.whole[digits.whole[i] - '0'].advance;
        }
        return width;
    }

    static void drawDepthGlyph(Tile& tile, Point point, Point offset, const DepthGlyph& glyph, Color color) {
        for (const auto& box : glyph.ink) {
            const auto alpha = ((color >> 24) * box.alpha + 127) / 255;
            const Color shade = (color & 0x00FFFFFFU) | (alpha << 24);
            pixelBox(tile, point, offset.x + box.x, offset.y + box.y, box.width, box.height, shade);
        }
    }

    static double depthText(Tile& tile, Point point, double depth, double baseline, Color color) {
        const auto digits = depthDigits(depth, tile.soundingUnit);
        if (!digits) {
            return 0;
        }
        const auto& font = depthFont();
        const double width = depthDigitsWidth(*digits);
        double x = -width * 0.5;
        for (std::size_t i = 0; i < digits->count; ++i) {
            const auto& glyph = font.whole[digits->whole[i] - '0'];
            drawDepthGlyph(tile, point, {x, baseline}, glyph, color);
            x += glyph.advance;
        }
        if (digits->tenth != 0) {
            drawDepthGlyph(tile, point, {x, baseline - 1.0}, font.tenths[digits->tenth], color);
        }
        if (depth < 0) {
            pixelStroke(tile, point, {-width * 0.5, baseline - 2.4}, {width * 0.5, baseline - 2.4},
                        0.9, color);
        }
        return width;
    }

    double drawDepthLabel(Pass pass, double cutoff, Point point, double depth, double baseline,
                          VisibilityMetadata visibility) {
        double width = 0;
        const auto group = nextLayoutGroup();
        for (const auto unit : soundingUnits) {
            auto& tile = tileFor(pass, cutoff, point, ChartLayer::symbols, unit);
            const auto first = static_cast<std::uint32_t>(tile.vertices.size());
            width = std::max(width, depthText(tile, point, depth, baseline, ink));
            markAnnotation(tile, group, first, visibility.parent ? LayoutKind::navigationText : LayoutKind::text,
                           visibility);
        }
        return width;
    }

    void drawSounding(Tile& tile, const Sounding& sounding) const {
        constexpr double baseline = -4.5;
        const auto color = sounding.depth && *sounding.depth > safetyDepth_ ? shore : ink;
        double width{};
        if (sounding.depth) {
            width = depthText(tile, sounding.point, *sounding.depth, baseline, color);
        } else {
            const auto& glyph = depthFont().unknown;
            width = glyph.advance;
            drawDepthGlyph(tile, sounding.point, {-width * 0.5, baseline}, glyph, color);
        }
        if (sounding.swept) {
            pixelStroke(tile, sounding.point, {-width * 0.5 - 1.5, 7}, {width * 0.5 + 1.5, 7},
                        0.9, color);
        }
        if (sounding.uncertain) {
            const auto edge = [&](double turn) {
                const auto angle = turn * 2 * std::numbers::pi;
                return Point{(width * 0.5 + 3) * std::cos(angle), 8.0 * std::sin(angle)};
            };
            constexpr int dashes = 12;
            for (int index = 0; index < dashes; ++index) {
                const auto start = static_cast<double>(index) / dashes;
                pixelStroke(tile, sounding.point, edge(start), edge(start + 0.42 / dashes), 0.85, color);
            }
        }
    }

    static Bounds soundingTextOffsets(const Sounding& sounding) {
        int width = 0;
        if (sounding.depth) {
            for (const auto unit : soundingUnits) {
                if (const auto digits = depthDigits(*sounding.depth, unit)) {
                    width = std::max(width, depthDigitsWidth(*digits));
                }
            }
        } else {
            width = depthFont().unknown.advance;
        }
        const double halfWidth = width * 0.5 +
            (sounding.uncertain ? 3.5 : sounding.swept ? 2.0 : 0.75);
        const double bottom = sounding.uncertain ? -8.5 : sounding.depth.value_or(0) < 0 ? -8.0 : -6.0;
        const double top = sounding.uncertain ? 8.5 : sounding.swept ? 7.5 : 6.0;
        return {-halfWidth, bottom, halfWidth, top};
    }

    static bool depthTextCollision(Point sounding, Bounds text, Point obstacle, Bounds footprint,
                                   double farthest, double closest) {
        if (farthest < closest) {
            return false;
        }
        // Both footprints are fixed in logical pixels. Their anchor separation
        // is proportional to 1 / mpp, so test the common visible scale interval.
        double minimum = 1 / farthest;
        double maximum = 1 / closest;
        const auto overlaps = [&](double distance, double low, double high) {
            if (distance == 0) {
                return low <= 0 && high >= 0;
            }
            const auto [enter, exit] = std::minmax({low / distance, high / distance});
            minimum = std::max(minimum, enter);
            maximum = std::min(maximum, exit);
            return minimum <= maximum;
        };
        return overlaps(sounding.x - obstacle.x, footprint.west - text.east, footprint.east - text.west) &&
               overlaps(sounding.y - obstacle.y, footprint.south - text.north, footprint.north - text.south);
    }

    void addSounding(const OGRPoint& point, Point projected, const OGRFeature& feature) {
        auto depth = number(feature, "DEPTH");
        if (!depth && point.Is3D() && std::isfinite(point.getZ())) {
            depth = point.getZ();
        }
        const auto positionQuality = number(feature, "QUAPOS");
        bool uncertain = hasCode(feature, "STATUS", 18) ||
            (positionQuality && *positionQuality >= 2 && *positionQuality <= 9);
        enc_codes::fieldCodes(feature, "QUASOU", [&](int code) {
            if (code == 2) {
                depth.reset();
            }
            uncertain |= code == 3 || code == 4 || code == 5 || code == 8 || code == 9;
        });
        if (depth && std::abs(*depth) > 12'000) {
            depth.reset();
        }
        const bool swept = hasCode(feature, "TECSOU", 4) || hasCode(feature, "TECSOU", 6);
        store_.addSounding({projected, depth, scaleLimit(feature), uncertain, swept, 0, sourceRecord_,
                            sourceScale(feature), hasCode(feature, "EXPSOU", 2)});
    }

    void drawSoundings() {
        // Admit shallower values first, retaining earlier choices when a finer
        // band adds detail. Preserve exact SCAMIN within each band.
        constexpr double closest = 0.025;
        const double initial = std::max(nativePixel_ * 1.6, closest);
        const auto obstacle = store_.maxObstacle();
        auto remaining = store_.soundingCount();
        for (double mpp = initial; remaining != 0;) {
            checkStop(stop_);
            const double next = std::max(mpp / std::numbers::sqrt2, closest);
            const double spacingX = 19 * mpp;
            const double spacingY = 15 * mpp;
            const auto cell = [&](Point point) {
                return std::pair{static_cast<std::int64_t>(std::floor(point.x / spacingX)),
                                 static_cast<std::int64_t>(std::floor(point.y / spacingY))};
            };
            store_.clearPoints();
            store_.soundings([&](sqlite3_int64, const Sounding& sounding) {
                if (sounding.visibleCutoff > 0.0F) {
                    const auto [x, y] = cell(sounding.point);
                    store_.putPoint(x, y, sounding.point);
                }
            });
            store_.soundings([&](sqlite3_int64 id, const Sounding& sounding) {
                checkStop(stop_);
                if (sounding.visibleCutoff != 0.0F || sounding.scaleLimit < next) return;
                const auto [x, y] = cell(sounding.point);
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (const auto neighbor = store_.pointAt(x + dx, y + dy); neighbor &&
                            std::abs(sounding.point.x - neighbor->x) < spacingX &&
                            std::abs(sounding.point.y - neighbor->y) < spacingY) {
                            return;
                        }
                    }
                }
                if (obstacle.x != 0) {
                    const auto rect = soundingTextOffsets(sounding);
                    const double xMargin = (rect.east + obstacle.x) * mpp;
                    const double yMargin = (std::max(-rect.south, rect.north) + obstacle.y) * mpp;
                    const Bounds search{sounding.point.x - xMargin, sounding.point.y - yMargin,
                                        sounding.point.x + xMargin, sounding.point.y + yMargin};
                    if (store_.anyObstacle(search, [&](const DepthObstacle& item) {
                        const double cutoff = item.cutoff > 0 ? item.cutoff : mpp;
                        const double farthest = std::min({cutoff, mpp, sounding.scaleLimit});
                        return depthTextCollision(sounding.point, rect, item.point, item.offsets, farthest, closest);
                    })) return;
                }
                store_.soundingCutoff(id, std::min(sounding.scaleLimit, mpp));
                store_.putPoint(x, y, sounding.point);
                --remaining;
            });
            if (mpp == closest) break;
            mpp = next;
        }
        store_.soundings([&](sqlite3_int64, const Sounding& sounding) {
            if (sounding.visibleCutoff == 0.0F) return;
            checkStop(stop_);
            selectFeature(sounding.sourceRecord, sounding.depth ? static_cast<float>(*sounding.depth)
                                                                 : std::numeric_limits<float>::quiet_NaN());
            const auto group = nextLayoutGroup();
            const VisibilityMetadata visibility{.feature = static_cast<std::uint64_t>(group) << 32U,
                .sourceScale = sounding.sourceScale, .category = VisibilityClass::sounding,
                .source = sounding.sourceScale ? ScaleSource::s57 : ScaleSource::none,
                .isolatedSounding = sounding.exceptionalShoal};
            const auto rank = static_cast<float>(sounding.depth.value_or(std::numeric_limits<float>::max()));
            for (const auto unit : soundingUnits) {
                auto& tile = tileFor(Pass::soundings, sounding.visibleCutoff, sounding.point,
                                     ChartLayer::soundings, unit);
                const auto first = static_cast<std::uint32_t>(tile.vertices.size());
                drawSounding(tile, sounding);
                markAnnotation(tile, group, first, LayoutKind::sounding, visibility, rank);
            }
        });
    }

    static bool hasCode(const OGRFeature& feature, const char* field, int expected) {
        bool found = false;
        enc_codes::fieldCodes(feature, field, [&](int code) { found |= code == expected; });
        return found;
    }

    static int firstCode(const OGRFeature& feature, const char* field) {
        std::optional<int> first;
        enc_codes::fieldCodes(feature, field, [&](int code) {
            if (!first) {
                first = code;
            }
        });
        return first.value_or(0);
    }

    static std::vector<Color> aidColors(const OGRFeature& feature) {
        static constexpr std::array<Color, 14> colors{
            ink, color(252, 251, 234), ink, color(202, 42, 51), color(30, 153, 84),
            color(39, 107, 189), color(250, 210, 32), color(133, 137, 136),
            color(125, 83, 53), color(240, 180, 28), color(130, 85, 167),
            color(242, 127, 35), color(179, 41, 159), color(230, 127, 173),
        };
        std::vector<Color> result;
        enc_codes::fieldCodes(feature, "COLOUR", [&](int code) {
            if (code > 0 && static_cast<unsigned>(code) < colors.size()) {
                result.push_back(colors[static_cast<unsigned>(code)]);
            }
        });
        if (result.empty()) {
            result.push_back(ink);
        }
        return result;
    }

    static Point polar(double bearing, double radius, Point origin = {}) {
        const double angle = bearing * (std::numbers::pi / 180.0);
        return {origin.x + std::sin(angle) * radius, origin.y + std::cos(angle) * radius};
    }

    static void pixelDisc(Tile& tile, Point point, Point center, double radius, Color tint) {
        constexpr int segments = 16;
        Point first = polar(0, radius, center);
        for (int index = 1; index <= segments; ++index) {
            const auto next = polar(360.0 * index / segments, radius, center);
            pixelTriangle(tile, point, center, first, next, tint);
            first = next;
        }
    }

    static void pixelArc(Tile& tile, Point point, Point center, double radius, double start, double sweep,
                         double width, Color tint, bool dashed = false) {
        if (sweep < 0.01) {
            return;
        }
        const auto segments = std::max(1, static_cast<int>(std::ceil(sweep / (radius > 20 ? 4.0 : 15.0))));
        for (int index = 0; index < segments; ++index) {
            if (dashed && index % 2 != 0) {
                continue;
            }
            pixelStroke(tile, point, polar(start + sweep * index / segments, radius, center),
                        polar(start + sweep * (index + 1) / segments, radius, center), width, tint);
        }
    }

    static void pixelPolygon(Tile& tile, Point point, std::span<const Point> polygon, Color tint) {
        for (std::size_t index = 2; index < polygon.size(); ++index) {
            pixelTriangle(tile, point, polygon.front(), polygon[index - 1], polygon[index], tint);
        }
    }

    static void pixelOutline(Tile& tile, Point point, std::span<const Point> polygon,
                             double width, Color tint) {
        for (std::size_t index = 0; index < polygon.size(); ++index) {
            const auto first = polygon[index];
            const auto next = polygon[(index + 1) % polygon.size()];
            if (first.x != next.x || first.y != next.y) {
                pixelStroke(tile, point, first, next, width, tint);
            }
        }
    }

    static double colorAxis(Point point, int pattern) {
        if (pattern == 2) {
            return point.x;
        }
        if (pattern == 3) {
            return point.x - point.y;
        }
        return -point.y; // S-57 records horizontal colours from top to bottom.
    }

    static std::vector<Point> clipColorBand(std::span<const Point> polygon, int pattern,
                                            double boundary, bool lower) {
        std::vector<Point> clipped;
        if (polygon.empty()) {
            return clipped;
        }
        auto first = polygon.back();
        auto firstDistance = colorAxis(first, pattern) - boundary;
        for (const auto next : polygon) {
            const auto nextDistance = colorAxis(next, pattern) - boundary;
            const bool firstInside = lower ? firstDistance >= 0 : firstDistance <= 0;
            const bool nextInside = lower ? nextDistance >= 0 : nextDistance <= 0;
            if (firstInside != nextInside) {
                const auto t = firstDistance / (firstDistance - nextDistance);
                clipped.push_back({first.x + t * (next.x - first.x), first.y + t * (next.y - first.y)});
            }
            if (nextInside) {
                clipped.push_back(next);
            }
            first = next;
            firstDistance = nextDistance;
        }
        return clipped;
    }

    static void paintAidBody(Tile& tile, Point point, std::initializer_list<Point> corners,
                             const OGRFeature& feature) {
        const std::span polygon(corners.begin(), corners.size());
        const auto tones = aidColors(feature);
        const auto pattern = firstCode(feature, "COLPAT");
        pixelPolygon(tile, point, polygon, tones.front());
        if (tones.size() > 1) {
            if (pattern == 6) {
                pixelOutline(tile, point, polygon, 2.9, tones[1]);
            } else if (pattern == 4) {
                const auto [left, right] = std::ranges::minmax_element(polygon, {}, &Point::x);
                const auto [bottom, top] = std::ranges::minmax_element(polygon, {}, &Point::y);
                const auto middleX = (left->x + right->x) * 0.5;
                const auto middleY = (bottom->y + top->y) * -0.5;
                for (int column = 0; column != 2; ++column) {
                    const auto half = clipColorBand(polygon, 2, middleX, column != 0);
                    for (int row = 0; row != 2; ++row) {
                        const auto square = clipColorBand(half, 1, middleY, row != 0);
                        const auto color = tones[(tones.size() == 2 ? row + column : row * 2 + column) %
                                                 tones.size()];
                        pixelPolygon(tile, point, square, color);
                    }
                }
            } else {
                const auto [first, last] = std::ranges::minmax_element(polygon, {},
                    [pattern](Point p) { return colorAxis(p, pattern); });
                const auto minimum = colorAxis(*first, pattern);
                const auto thickness = (colorAxis(*last, pattern) - minimum) / tones.size();
                for (std::size_t band = 1; band < tones.size(); ++band) {
                    const auto lower = minimum + band * thickness;
                    auto clipped = clipColorBand(polygon, pattern, lower, true);
                    clipped = clipColorBand(clipped, pattern, lower + thickness, false);
                    pixelPolygon(tile, point, clipped, tones[band]);
                }
            }
        }
        pixelOutline(tile, point, polygon, 1.45, ink);
    }

    static void drawBuoy(Tile& tile, Point point, const OGRFeature& feature) {
        switch (firstCode(feature, "BOYSHP")) {
        case 1: // Conical buoy.
            paintAidBody(tile, point, {{-6, 2}, {6, 2}, {3, 10}, {0, 14}, {-3, 9}}, feature);
            break;
        case 3: // Spherical buoy.
            paintAidBody(tile, point, {{-5, 2}, {5, 2}, {7, 5}, {6, 9}, {3, 12}, {-2, 11}, {-6, 7}}, feature);
            break;
        case 4: // Pillar buoy.
            paintAidBody(tile, point, {{-6, 2}, {6, 2}, {5, 5}, {-5, 5}}, feature);
            paintAidBody(tile, point, {{-2.5, 5}, {2.5, 5}, {4, 15}, {-0.5, 15}}, feature);
            break;
        case 5: // Spar buoy.
            paintAidBody(tile, point, {{-3.5, 2}, {1.5, 2}, {5, 15}, {0.5, 15}}, feature);
            break;
        case 6: // Barrel buoy.
            paintAidBody(tile, point, {{-7, 3}, {-4, 2}, {5, 2}, {7, 5}, {6, 9}, {-5, 9}, {-7, 6}}, feature);
            break;
        case 7: // Superbuoy.
            paintAidBody(tile, point, {{-9, 2}, {9, 2}, {8, 8}, {-8, 8}}, feature);
            pixelStroke(tile, point, {0, 8}, {0, 15}, 1.55, ink);
            pixelStroke(tile, point, {-4, 13}, {4, 13}, 1.2, ink);
            break;
        case 8: // Ice buoy.
            paintAidBody(tile, point, {{-7, 4}, {-3, 2}, {4, 2}, {8, 6}, {4, 12}, {-3, 10}}, feature);
            break;
        default: // Can buoy and generic floating aids.
            paintAidBody(tile, point, {{-6, 2}, {6, 2}, {8, 10}, {-4, 10}}, feature);
            break;
        }
        pixelArc(tile, point, {}, 2.3, 0, 360, 1.1, ink);
    }

    static void drawBeacon(Tile& tile, Point point, const OGRFeature& feature) {
        switch (firstCode(feature, "BCNSHP")) {
        case 2: // Withy.
            pixelStroke(tile, point, {}, {0, 13}, 1.5, ink);
            pixelStroke(tile, point, {0, 10}, {-3.7, 15}, 1.3, ink);
            pixelStroke(tile, point, {0, 10}, {3.7, 15}, 1.3, ink);
            break;
        case 3: // Beacon tower.
            paintAidBody(tile, point, {{-4.5, 2}, {4.5, 2}, {2.5, 14}, {-2.5, 14}}, feature);
            break;
        case 4: // Lattice beacon.
            pixelStroke(tile, point, {-5.2, 2}, {-2.4, 14}, 1.6, ink);
            pixelStroke(tile, point, {5.2, 2}, {2.4, 14}, 1.6, ink);
            pixelStroke(tile, point, {-4.8, 3}, {3.1, 11}, 1.3, ink);
            pixelStroke(tile, point, {4.8, 3}, {-3.1, 11}, 1.3, ink);
            pixelStroke(tile, point, {-3.2, 11}, {3.2, 11}, 1.3, ink);
            break;
        case 6: // Cairn.
            paintAidBody(tile, point, {{-7, 2}, {7, 2}, {3, 8}, {-2.5, 11}}, feature);
            break;
        case 7: // Buoyant beacon.
            drawBuoy(tile, point, feature);
            return;
        default: // Stake, pile, or generic fixed aid.
            pixelStroke(tile, point, {}, {0, 9}, 1.7, ink);
            paintAidBody(tile, point, {{-5, 8}, {5, 8}, {5, 15}, {-5, 15}}, feature);
            break;
        }
        pixelDisc(tile, point, {}, 1.6, ink);
    }

    static void drawTopmark(Tile& tile, Point point, const OGRFeature& feature, bool attached) {
        const auto tint = aidColors(feature).front();
        const double y = attached ? 20.0 : 8.0;
        const auto shape = firstCode(feature, "TOPSHP");
        const auto cone = [&](double center, bool up) {
            const double sign = up ? 1 : -1;
            pixelTriangle(tile, point, {-4, center - 2.5 * sign}, {4, center - 2.5 * sign},
                          {0, center + 3.5 * sign}, tint);
        };
        const auto sphere = [&](double center) { pixelDisc(tile, point, {0, center}, 3.5, tint); };
        const auto cross = [&](double center, bool upright) {
            if (upright) {
                pixelStroke(tile, point, {-4, center}, {4, center}, 1.6, tint);
                pixelStroke(tile, point, {0, center - 4}, {0, center + 4}, 1.6, tint);
            } else {
                pixelStroke(tile, point, {-3.5, center - 3.5}, {3.5, center + 3.5}, 1.6, tint);
                pixelStroke(tile, point, {-3.5, center + 3.5}, {3.5, center - 3.5}, 1.6, tint);
            }
        };
        const auto diamond = [&](double center) {
            pixelTriangle(tile, point, {-4, center}, {4, center}, {0, center + 4}, tint);
            pixelTriangle(tile, point, {-4, center}, {4, center}, {0, center - 4}, tint);
        };
        pixelStroke(tile, point, {0, attached ? 13.0 : 0.0}, {0, y - 2}, 1.3, ink);
        switch (shape) {
        case 1: case 24: cone(y, true); break;
        case 2: case 25: cone(y, false); break;
        case 3: case 26: sphere(y); break;
        case 4: sphere(y); sphere(y + 8); break;
        case 7: cross(y, false); break;
        case 8: cross(y, true); break;
        case 9: case 12: diamond(y); break;
        case 10: cone(y, true); cone(y + 8, false); break;
        case 11: cone(y, false); cone(y + 8, true); break;
        case 13: cone(y, true); cone(y + 8, true); break;
        case 14: cone(y, false); cone(y + 8, false); break;
        case 15: case 16: {
            const double direction = shape == 15 ? 1 : -1;
            pixelStroke(tile, point, {0, y - 3}, {0, y + 3}, 1.5, tint);
            pixelStroke(tile, point, {0, y}, {-4, y + direction * 4}, 1.5, tint);
            pixelStroke(tile, point, {0, y}, {4, y + direction * 4}, 1.5, tint);
            break;
        }
        case 17: pixelBox(tile, point, 0, y, 7, 4, tint); break;
        case 18: diamond(y); sphere(y + 8); break;
        case 20: pixelBox(tile, point, -5, y - 2.5, 10, 5, tint); break;
        case 21: pixelBox(tile, point, -2.5, y - 4, 5, 8, tint); break;
        case 22: case 23: {
            const double sign = shape == 22 ? 1 : -1;
            const std::array<Point, 4> plate{{{-4.5, y - 3 * sign}, {4.5, y - 3 * sign},
                               {2.5, y + 3 * sign}, {-2.5, y + 3 * sign}}};
            pixelPolygon(tile, point, plate, tint);
            break;
        }
        case 27: cross(y, true); cross(y + 9, true); break;
        case 28:
            pixelStroke(tile, point, {0, y - 3}, {0, y + 3}, 1.8, tint);
            pixelStroke(tile, point, {-4, y + 3}, {4, y + 3}, 1.8, tint);
            break;
        case 29: sphere(y); cone(y + 8, true); break;
        case 30: sphere(y); cross(y + 9, true); break;
        case 31: sphere(y); diamond(y + 9); break;
        case 32: cone(y, true); sphere(y + 8); break;
        default: pixelBox(tile, point, -3.5, y - 3.5, 7, 7, tint); break;
        }
    }

    static void lightLeg(Tile& tile, Point point, double direction, double length) {
        for (double run = 4; run < length; run += 8) {
            pixelStroke(tile, point, polar(direction, run), polar(direction, std::min(run + 4.5, length)),
                        0.95, ink);
        }
    }

    std::uint32_t drawLight(Tile& tile, Point point, const OGRFeature& feature, std::uint32_t firstBodyVertex) {
        const auto first = number(feature, "SECTR1");
        const auto second = number(feature, "SECTR2");
        const auto orientation = number(feature, "ORIENT");
        const auto nominalRange = number(feature, "VALNMR").value_or(0);
        const auto lightCode = firstCode(feature, "COLOUR");
        const auto tint = lightCode == 0 || lightCode == 1 ? color(255, 223, 52) : aidColors(feature).front();
        if (hasCode(feature, "CATLIT", 8) || hasCode(feature, "CATLIT", 11)) {
            const std::array<Point, 4> beam{{{-6, 3}, {6, 3}, {2, -3}, {-2, -3}}};
            pixelPolygon(tile, point, beam, tint);
            pixelOutline(tile, point, beam, 1.15, ink);
            pixelStroke(tile, point, {-5, 5}, {5, 5}, 1.1, ink);
            return firstBodyVertex;
        }
        if (hasCode(feature, "CATLIT", 9)) {
            const std::array<Point, 4> detector{{{0, 5}, {4, 0}, {0, -5}, {-4, 0}}};
            pixelOutline(tile, point, detector, 1.4, purple);
            pixelDisc(tile, point, {}, 1.5, ink);
            return firstBodyVertex;
        }
        const bool special = hasCode(feature, "CATLIT", 5) || hasCode(feature, "CATLIT", 6);
        const bool directional = hasCode(feature, "CATLIT", 1) || hasCode(feature, "CATLIT", 16);
        const bool sector = first && second && *first >= 0 && *first <= 360 && *second >= 0 && *second <= 360;
        const double sweep = sector ? std::fmod(*second - *first + 360.0, 360.0) : 0.0;
        constexpr double majorRadius = 76;
        constexpr double normalRadius = 54;
        const bool major = nominalRange >= 10 && !special && firstCode(feature, "LITCHR") != 12;
        std::optional<VisibilityController> controller;
        const auto markSector = [&] {
            auto sector = markVisibility_;
            sector.parent = sector.feature;
            sector.dependentGeometry = true;
            const auto end = static_cast<std::uint32_t>(tile.vertices.size());
            if (firstBodyVertex != end) {
                if (!controller) {
                    controller = VisibilityController{point, markVisibility_, store_.supportBody(markVisibility_.parent, point)};
                }
                tile.markLayout({0, firstBodyVertex, end - firstBodyVertex, 0, LayoutKind::geometry, false, sector},
                                &*controller);
            }
            firstBodyVertex = end;
        };
        if (sweep > 0.01 || major) {
            // The ENC bearing is toward the light from seaward; draw the
            // coverage on the reciprocal true bearing from the light.
            const auto start = sweep > 0.01 ? *first + 180.0 : 0.0;
            const auto arc = sweep > 0.01 ? sweep : 360.0;
            const auto radius = major ? majorRadius : normalRadius;
            const bool obscured = hasCode(feature, "LITVIS", 3) || hasCode(feature, "LITVIS", 7) ||
                                  hasCode(feature, "LITVIS", 8);
            pixelArc(tile, point, {}, radius, start, arc, 3.1, ink, obscured);
            if (!obscured) {
                pixelArc(tile, point, {}, radius, start, arc, 1.6, tint);
            }
            if (sweep > 0.01) {
                lightLeg(tile, point, start, radius);
                lightLeg(tile, point, start + sweep, radius);
            }
            markSector();
        } else {
            const bool oriented = directional && orientation && *orientation >= 0 && *orientation <= 360;
            const double bearing = oriented ? *orientation + 180.0 : lightCode == 4 ? 135.0 : 45.0;
            if (oriented) {
                lightLeg(tile, point, bearing, 42);
                markSector();
            }
            const std::array flare{polar(bearing, 1.4), polar(bearing - 18, 14),
                                   polar(bearing, 16), polar(bearing + 18, 14)};
            pixelPolygon(tile, point, flare, tint);
            pixelOutline(tile, point, flare, 1.0, ink);
        }
        pixelDisc(tile, point, {}, 2.05, ink);
        return firstBodyVertex;
    }

    static void drawAnchor(Tile& tile, Point point) {
        pixelArc(tile, point, {0, 6}, 2.1, 0, 360, 1.15, purple);
        pixelStroke(tile, point, {0, 4}, {0, -6}, 1.4, purple);
        pixelStroke(tile, point, {-4, 2}, {4, 2}, 1.3, purple);
        pixelArc(tile, point, {0, -1}, 6, 100, 160, 1.25, purple);
        pixelTriangle(tile, point, {-6.1, -0.5}, {-7.6, -4.5}, {-3.2, -2.8}, purple);
        pixelTriangle(tile, point, {6.1, -0.5}, {7.6, -4.5}, {3.2, -2.8}, purple);
    }

    static void drawLandmark(Tile& tile, Point point, const OGRFeature& feature) {
        switch (firstCode(feature, "CATLMK")) {
        case 3: case 7: case 17: case 20:
            pixelStroke(tile, point, {-4, -4}, {0, 8}, 1.6, ink);
            pixelStroke(tile, point, {4, -4}, {0, 8}, 1.6, ink);
            pixelStroke(tile, point, {-4, -4}, {4, -4}, 1.6, ink);
            pixelStroke(tile, point, {-2.4, 1}, {2.4, 1}, 1.4, ink);
            break;
        case 13:
            pixelDisc(tile, point, {0, 5}, 1.7, ink);
            pixelStroke(tile, point, {0, 3}, {0, -3}, 2.0, ink);
            pixelStroke(tile, point, {-3, -4}, {3, -4}, 1.6, ink);
            break;
        default:
            pixelArc(tile, point, {}, 4.2, 0, 360, 1.35, ink);
            pixelDisc(tile, point, {}, 1.25, ink);
            break;
        }
    }

    static void drawHazard(Tile& tile, Point point, Mark mark, const OGRFeature& feature) {
        const auto waterLevel = firstCode(feature, "WATLEV");
        const bool exposed = waterLevel == 1 || waterLevel == 2;
        const auto wreckType = mark == Mark::wreck ? firstCode(feature, "CATWRK") : 0;
        if (mark == Mark::wreck && (exposed || wreckType == 4 || wreckType == 5)) {
            const std::array<Point, 4> hull{{{-8, 2}, {8, 2}, {5, -3.5}, {-5, -3.5}}};
            pixelPolygon(tile, point, hull, ink);
            pixelStroke(tile, point, {0, 2}, {0, 8}, 1.4, ink);
            pixelStroke(tile, point, {-3, 5}, {3, 5}, 1.2, ink);
            return;
        }
        if (mark == Mark::rock) {
            pixelStroke(tile, point, {-3.5, -3.5}, {3.5, 3.5}, 1.55, ink);
            pixelStroke(tile, point, {-3.5, 3.5}, {3.5, -3.5}, 1.55, ink);
            if (waterLevel == 4 || waterLevel == 5) {
                for (int bearing = 0; bearing < 360; bearing += 90) {
                    pixelDisc(tile, point, polar(bearing, 4.2), 0.9, ink);
                }
                return;
            }
        } else if (mark == Mark::wreck) {
            pixelStroke(tile, point, {-5, 0}, {5, 0}, 1.35, ink);
            pixelStroke(tile, point, {-3.5, -1.9}, {-2.5, 2}, 1.2, ink);
            pixelStroke(tile, point, {0, -2.2}, {0, 2.2}, 1.2, ink);
            pixelStroke(tile, point, {3.5, -1.9}, {2.5, 2}, 1.2, ink);
        } else if (exposed) {
            pixelBox(tile, point, -2, -2, 4, 4, ink);
        }
        for (int bearing = 0; bearing < 360; bearing += 30) {
            pixelDisc(tile, point, polar(bearing, 7), 0.62, ink);
        }
    }

    void drawMark(Point point, Mark mark, const OGRFeature& feature) {
        if (mark == Mark::none) {
            return;
        }
        const bool hazardous = mark == Mark::rock || mark == Mark::wreck || mark == Mark::obstruction;
        const Pass pass = hazardous ? Pass::hazardSymbols : mark == Mark::light ? Pass::lights : Pass::aids;
        const auto cutoff = markVisibility_.ruleOverridesSource ? 0.0 : markVisibility_.sourceScale * projectedPixel_;
        auto& tile = tileFor(pass, cutoff, point, ChartLayer::symbols);
        auto first = static_cast<std::uint32_t>(tile.vertices.size());
        switch (mark) {
        case Mark::buoy: drawBuoy(tile, point, feature); break;
        case Mark::beacon: drawBeacon(tile, point, feature); break;
        case Mark::light: first = drawLight(tile, point, feature, first); break;
        case Mark::lightFloat:
            paintAidBody(tile, point, {{-6, 1}, {6, 1}, {7, 5}, {-7, 5}}, feature);
            pixelStroke(tile, point, {0, 6}, {0, 12}, 1.4, ink);
            pixelDisc(tile, point, {0, 12}, 2.0, color(255, 223, 52));
            break;
        case Mark::lightVessel:
            paintAidBody(tile, point, {{-7, 3}, {8, 3}, {5, -2}, {-5, -2}}, feature);
            pixelStroke(tile, point, {0, 3}, {0, 11}, 1.45, ink);
            pixelStroke(tile, point, {-3, 9}, {3, 9}, 1.15, ink);
            pixelDisc(tile, point, {0, 11}, 1.9, color(255, 223, 52));
            break;
        case Mark::topmark: drawTopmark(tile, point, feature, true); break;
        case Mark::daymark: drawTopmark(tile, point, feature, false); break;
        case Mark::mooring: {
            const auto category = firstCode(feature, "CATMOR");
            if (category == 7) {
                drawBuoy(tile, point, feature);
            } else if (category == 1 || category == 2) {
                pixelBox(tile, point, -2.8, -2.8, 5.6, 5.6, ink);
                pixelBox(tile, point, -1.5, -1.5, 3, 3, color(225, 184, 116));
            } else {
                pixelDisc(tile, point, {}, 2.0, ink);
            }
            break;
        }
        case Mark::anchor: drawAnchor(tile, point); break;
        case Mark::berth: pixelArc(tile, point, {}, 5.6, 0, 360, 1.05, purple); break;
        case Mark::pilot:
            pixelArc(tile, point, {}, 6.5, 0, 360, 1.2, purple);
            pixelDisc(tile, point, {}, 1.6, purple);
            break;
        case Mark::radarBeacon:
            pixelBox(tile, point, -1.8, -1.8, 3.6, 3.6, purple);
            pixelArc(tile, point, {}, 6, 0, 360, 1.2, purple, true);
            break;
        case Mark::fogSignal:
            pixelTriangle(tile, point, {1, -1}, {6, -3}, {6, 3}, ink);
            pixelArc(tile, point, {5, 0}, 5.5, 30, 120, 1.05, purple);
            pixelArc(tile, point, {5, 0}, 8, 30, 120, 1.05, purple);
            break;
        case Mark::wreck: case Mark::rock: case Mark::obstruction:
            drawHazard(tile, point, mark, feature);
            break;
        case Mark::landmark: drawLandmark(tile, point, feature); break;
        case Mark::restricted:
            pixelArc(tile, point, {}, 6, 0, 360, 1.1, purple);
            pixelStroke(tile, point, {-4.5, 0}, {4.5, 0}, 1.3, purple);
            break;
        case Mark::none: break;
        }
        if (const auto relief = reliefKind(point, mark, feature)) tile.markRelief(*relief, first);
        markAnnotation(tile, nextLayoutGroup(), first, LayoutKind::symbol, markVisibility_);
        if (hazardous) {
            if (const auto depth = hazardDepth(feature)) {
                const auto textCutoff = limit(feature, 1.5);
                const VisibilityMetadata text{.feature = markVisibility_.feature, .parent = markVisibility_.feature,
                    .sourceScale = markVisibility_.sourceScale, .category = VisibilityClass::annotation,
                    .source = markVisibility_.source};
                const auto width = drawDepthLabel(Pass::hazardSymbols, textCutoff, point, *depth, -15, text);
                if (width > 0) {
                    const double extent = width * 0.5 + 1.5;
                    store_.addObstacle({point, {-extent, -19, extent, -3}, textCutoff});
                }
            }
        }
    }

    std::optional<ReliefKind> reliefKind(Point point, Mark mark, const OGRFeature& feature) {
        const bool body = mark == Mark::buoy || mark == Mark::lightFloat || mark == Mark::lightVessel ||
                          (mark == Mark::mooring && firstCode(feature, "CATMOR") == 7);
        if (body) return store_.firstBuoy(point) ? std::optional(ReliefKind::buoy) : std::nullopt;
        if (mark != Mark::light && mark != Mark::topmark && mark != Mark::landmark) return std::nullopt;
        const auto anchor = associationAnchor(feature.GetGeometryRef());
        if (!anchor) return std::nullopt;
        const auto aids = store_.reliefAids(*anchor);
        const auto has = [&](ReliefAid aid) { return (aids & reliefAidBit(aid)) != 0; };
        if (has(ReliefAid::beacon)) return std::nullopt;
        if (has(ReliefAid::floating)) {
            return mark == Mark::landmark ? std::nullopt : std::optional(ReliefKind::buoy);
        }
        const bool landmark = mark != Mark::landmark || std::string_view(feature.GetDefnRef()->GetName()) == "LNDMRK";
        if (mark != Mark::topmark && landmark && has(ReliefAid::light) && has(ReliefAid::structure)) {
            return ReliefKind::lighthouse;
        }
        return std::nullopt;
    }

    static std::optional<double> hazardDepth(const OGRFeature& feature) {
        if (hasCode(feature, "QUASOU", 2) || hasCode(feature, "QUASOU", 5)) return std::nullopt;
        return number(feature, "VALSOU");
    }

    void drawDepthContourLabel(const OGRLineString& line, const OGRFeature& feature) {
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

    void drawArea(const OGRPolygon& polygon, const OGRFeature& feature, const Style& style, double cutoff) {
        auto area = style.fill || style.mark != Mark::none ? projectPolygon(polygon) : shape(nullptr);
        if (style.fill) {
            fill(area.get(), style.pass, style.fill, cutoff);
        }
        if (style.edge) {
            if (const auto* exterior = polygon.getExteriorRing()) {
                line(*exterior, style, cutoff);
            }
            for (int index = 0; index < polygon.getNumInteriorRings(); ++index) {
                line(*polygon.getInteriorRing(index), style, cutoff);
            }
        }
        if (area && style.mark != Mark::none) {
            auto location = shape(GEOSPointOnSurface_r(geos_.handle, area.get()));
            Point point;
            if (location && GEOSGeomGetX_r(geos_.handle, location.get(), &point.x) &&
                GEOSGeomGetY_r(geos_.handle, location.get(), &point.y)) {
                drawMark(point, style.mark, feature);
            }
        }
    }

    void readGeometry(const OGRGeometry& geometry, std::string_view name,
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

    Chart chart_;
    std::stop_token stop_;
    GeosContext geos_;
    const double safetyDepth_;
    const double safetyContour_;
    const bool inland_;
    const double longitude_;
    const double projectedPixel_;
    const double nativePixel_;
    const double tileSize_;
    Shape coverage_{nullptr, GeosDeleter{geos_.handle}};
    Shape excluded_{nullptr, GeosDeleter{geos_.handle}};
    std::map<TileKey, Tile> tiles_;
    BasicPortrayalSpool store_;
    TileSink sink_;
    std::optional<TileSpool> tileSpool_;
    std::optional<CoverageSpool> coverageSpool_;
    Tile* sourceTile_{};
    std::uint32_t sourceRecord_{};
    std::uint32_t layoutGroup_{};
    std::uint64_t anonymousFeature_{std::uint64_t{1} << 32U};
    std::uint64_t featureIdentity_{};
    VisibilityMetadata markVisibility_{};
    std::uint32_t firstSourceVertex_{};
    float sourceDepth_{};
    std::size_t failedPolygons_{};
};

} // namespace

Chart compileEnc(const std::filesystem::path& baseCell, std::stop_token stop, const ChartDataset* ingested,
                 const PortrayalSettings& settings) {
    checkStop(stop);
    registerGdalDrivers();
    const char* const drivers[] = {"S57", nullptr};
    const char* const options[] = {
        "UPDATES=APPLY", "SPLIT_MULTIPOINT=ON", "ADD_SOUNDG_DEPTH=ON", "RECODE_BY_DSSI=ON", "LNAM_REFS=ON", nullptr,
    };
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(baseCell).c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                            drivers, options, nullptr)), GDALClose);
    if (!dataset) {
        throw std::runtime_error("Cannot open S-57 base cell " + baseCell.string() + ": " + CPLGetLastErrorMsg());
    }
    Chart chart;
    chart.name = baseCell.stem().string();
    chart.usageBand = usageBand(chart.name, 0);
    bool inland = false;
    if (auto* metadata = dataset->GetLayerByName("DSID")) {
        const Feature feature(metadata->GetNextFeature(), OGRFeature::DestroyFeature);
        if (feature) {
            const double scale = number(*feature, "DSPM_CSCL").value_or(0);
            if (scale >= 1 && scale <= std::numeric_limits<std::uint32_t>::max()) {
                chart.compilationScale = static_cast<std::uint32_t>(scale);
            }
            inland = number(*feature, "DSID_PRSP").value_or(0) == 10;
            chart.usageBand = inland
                ? (chart.compilationScale ? chartBandForScale(chart.compilationScale) : 0U)
                : usageBand(chart.name, number(*feature, "DSID_INTU").value_or(0));
        }
    }
    auto safetyContour = std::numeric_limits<double>::infinity();
    if (auto* contours = dataset->GetLayerByName("DEPCNT")) {
        contours->ResetReading();
        for (Feature entry(contours->GetNextFeature(), OGRFeature::DestroyFeature); entry;
             entry.reset(contours->GetNextFeature())) {
            checkStop(stop);
            if (const auto value = number(*entry, "VALDCO"); value && *value >= settings.safety_contour &&
                entry->GetGeometryRef() && !entry->GetGeometryRef()->IsEmpty()) {
                safetyContour = std::min(safetyContour, *value);
                if (safetyContour == settings.safety_contour) break;
            }
        }
    }
    chart.safetyPortrayal = CellSafetyPortrayal{settings.safety_depth, settings.safety_contour,
        std::isfinite(safetyContour) ? std::optional{safetyContour} : std::nullopt};
    if (!std::isfinite(safetyContour)) safetyContour = settings.safety_contour;
    MeshBuilder builder(std::move(chart), referenceCoordinates(*dataset, stop), stop,
                        std::filesystem::temp_directory_path(), settings.safety_depth, safetyContour, inland);
    for (const auto name : aidAssociationSources) {
        auto* layer = dataset->GetLayerByName(name.data());
        if (!layer) continue;
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            const auto owner = MeshBuilder::featureLongName(*feature);
            if (name.starts_with("BOY") || name == "TOPMAR") {
                builder.recordAidAnchor(name, feature->GetGeometryRef(), owner);
            }
            const auto referencesIndex = enc_codes::fieldIndex(*feature, "LNAM_REFS");
            const auto rolesIndex = enc_codes::fieldIndex(*feature, "FFPT_RIND");
            if (!owner || referencesIndex < 0 || rolesIndex < 0) continue;
            const auto* references = feature->GetFieldAsStringList(referencesIndex);
            int count{};
            const auto* roles = feature->GetFieldAsIntegerList(rolesIndex, &count);
            if (!roles || CSLCount(references) != count) continue;
            bool hasEquipment = false;
            for (int i = 0; i < count; ++i) {
                if (name == "TOPMAR" && roles[i] == 1) builder.linkAid(owner, longNameIdentity(references[i]));
                if (name != "TOPMAR" && roles[i] == 2) {
                    builder.linkAid(longNameIdentity(references[i]), owner);
                    hasEquipment = true;
                }
            }
            if (hasEquipment) builder.recordAidSupportBody(name, *feature, owner);
        }
    }
    for (const auto name : reliefAidSources) {
        auto* layer = dataset->GetLayerByName(name.data());
        if (!layer) continue;
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            builder.recordReliefAid(name, *feature);
        }
    }
    std::map<std::pair<std::string_view, std::string_view>, std::uint32_t> sourceRecords;
    if (ingested) {
        if (ingested->features.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("ENC dataset has too many records for portrayal");
        }
        for (std::size_t i = 0; i < ingested->features.size(); ++i) {
            const auto& entry = ingested->features[i];
            if (entry.kind != RecordKind::feature) continue;
            const auto [record, added] = sourceRecords.try_emplace(
                std::pair{std::string_view(entry.sourceType), std::string_view(entry.sourceId)},
                static_cast<std::uint32_t>(i + 1));
            if (!added) record->second = 0;
        }
    }
    for (int index = 0; index < dataset->GetLayerCount(); ++index) {
        auto* layer = dataset->GetLayer(index);
        if (!layer) {
            continue;
        }
        const std::string_view name = layer->GetName();
        if (!renderedLayer(name) && name != "M_COVR" && name != "SOUNDG") {
            continue;
        }
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            const std::string_view longName = feature->GetFieldAsString("LNAM");
            const std::string localName = longName.empty() ? std::string(name) + ':' +
                (feature->IsFieldSetAndNotNull(feature->GetFieldIndex("RCID"))
                    ? feature->GetFieldAsString("RCID") : std::to_string(feature->GetFID())) : std::string{};
            const auto record = sourceRecords.find({name, longName.empty() ? std::string_view(localName) : longName});
            builder.read(name, *feature, record == sourceRecords.end() ? 0 : record->second);
        }
    }
    return builder.finish();
}

Chart compileEnc(const std::filesystem::path& baseCell, const ChartRecordSource& records,
                 const TileSink& sink, const std::filesystem::path& workspace, std::stop_token stop,
                 const PortrayalSettings& settings) {
    checkStop(stop);
    auto safetyContour = std::numeric_limits<double>::infinity();
    std::optional<Point> fallback;
    std::optional<Point> coverage;
    records.replayKind(RecordKind::feature, [&](const ChartFeature& feature, std::size_t) {
        checkStop(stop);
        const auto name = std::string_view(feature.sourceType);
        if (name == "DEPCNT" && !feature.geometry.empty() && safetyContour > settings.safety_contour) {
            if (const auto* attribute = featureAttribute(feature.sourceAttributes, "VALDCO")) {
                auto contour = std::numeric_limits<double>::infinity();
                if (const auto* value = std::get_if<double>(attribute)) contour = *value;
                if (const auto* value = std::get_if<std::int64_t>(attribute)) contour = static_cast<double>(*value);
                if (contour >= settings.safety_contour) safetyContour = std::min(safetyContour, contour);
            }
        }
        if (!feature.bounds || coverage) return;
        if (name == "M_COVR") {
            const auto* category = featureAttribute(feature.sourceAttributes, "CATCOV");
            if (category && attributeText(*category) != "1") return;
        } else if (fallback || (!renderedLayer(name) && name != "SOUNDG")) {
            return;
        }
        const auto [minX, minY, maxX, maxY] = *feature.bounds;
        const double longitude = maxX - minX > 180 ? maxX : (minX + maxX) * 0.5;
        const double latitude = (minY + maxY) * 0.5;
        if (std::isfinite(longitude) && std::isfinite(latitude)) {
            (name == "M_COVR" ? coverage : fallback) = Point{longitude, latitude};
        }
    }, [&](std::string_view source, std::string_view) {
        return (!coverage && (!fallback || source == "M_COVR")) ||
               (source == "DEPCNT" && safetyContour > settings.safety_contour);
    });
    if (!coverage && !fallback) throw std::runtime_error("The S-57 cell contains no geographic geometry");

    Chart chart;
    chart.name = baseCell.stem().string();
    chart.compilationScale = records.metadata.compilationScale;
    const bool inland = isInlandEnc(records.metadata);
    chart.usageBand = inland
        ? (chart.compilationScale ? chartBandForScale(chart.compilationScale) : 0U)
        : usageBand(chart.name, records.metadata.usageBand);
    chart.safetyPortrayal = CellSafetyPortrayal{settings.safety_depth, settings.safety_contour,
        std::isfinite(safetyContour) ? std::optional{safetyContour} : std::nullopt};
    if (!std::isfinite(safetyContour)) safetyContour = settings.safety_contour;
    MeshBuilder builder(std::move(chart), coverage ? *coverage : *fallback, stop, workspace,
                        settings.safety_depth, safetyContour, inland, sink);
    records.replaySourceTypes(aidAssociationSources, ChartRecordLinks::required, [&](const ChartFeature& feature, std::size_t) {
        const auto owner = longNameIdentity(feature.sourceId);
        const bool topmark = feature.sourceType == "TOPMAR";
        const bool hasEquipment = !topmark && std::ranges::any_of(feature.links, [](const FeatureLink& link) {
            return link.kind == RecordKind::feature && link.role == "2";
        });
        if ((topmark || hasEquipment || feature.sourceType.starts_with("BOY")) && feature.bounds &&
            feature.bounds->minX == feature.bounds->maxX && feature.bounds->minY == feature.bounds->maxY) {
            const auto point = makePortrayalRecord(feature, EncStandard::s57);
            if (topmark || feature.sourceType.starts_with("BOY")) {
                builder.recordAidAnchor(feature.sourceType, point->GetGeometryRef(), owner);
            }
            if (hasEquipment) builder.recordAidSupportBody(feature.sourceType, *point, owner);
        }
        for (const auto& link : feature.links) {
            if (link.kind != RecordKind::feature) continue;
            if (topmark && link.role == "1") builder.linkAid(owner, longNameIdentity(link.targetId));
            if (!topmark && link.role == "2") builder.linkAid(longNameIdentity(link.targetId), owner);
        }
    }, stop);
    records.replaySourceTypes(reliefAidSources, ChartRecordLinks::optional, [&](const ChartFeature& feature, std::size_t) {
        if (!feature.bounds || feature.bounds->minX != feature.bounds->maxX ||
            feature.bounds->minY != feature.bounds->maxY) return;
        const auto point = makePortrayalRecord(feature, EncStandard::s57);
        builder.recordReliefAid(feature.sourceType, *point);
    }, stop);
    records.replayKind(RecordKind::feature, [&](const ChartFeature& feature, std::size_t ordinal) {
        checkStop(stop);
        if (ordinal > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("ENC dataset has too many records for portrayal");
        }
        const auto name = std::string_view(feature.sourceType);
        if (feature.geometry.empty() || (!renderedLayer(name) && name != "M_COVR" && name != "SOUNDG")) return;
        const auto row = makePortrayalRecord(feature, EncStandard::s57);
        builder.read(name, *row, static_cast<std::uint32_t>(ordinal));
    });
    return builder.finish();
}

} // namespace chart
