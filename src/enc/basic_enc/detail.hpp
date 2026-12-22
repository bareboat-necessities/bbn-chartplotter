/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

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
namespace basic_enc_detail {
using Color = std::uint32_t;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;

void checkStop(const std::stop_token& stop);

inline constexpr Color outside = color(218, 226, 226);
inline constexpr Color covered = color(231, 237, 236);
inline constexpr Color landFill = color(206, 197, 138);
inline constexpr Color landDetail = color(176, 158, 86);
inline constexpr Color dockFill = color(167, 181, 178);
inline constexpr Color shore = color(97, 104, 102);
inline constexpr Color depthContour = color(106, 139, 164);
inline constexpr Color ink = color(25, 46, 56);
inline constexpr Color deep = color(158, 206, 252);
inline constexpr Color routeBoundary = color(116, 133, 147);
inline constexpr Color regulation = color(186, 93, 196);
inline constexpr Color purple = color(151, 47, 127);
inline constexpr Color danger = color(146, 44, 103);

std::optional<double> number(const OGRFeature& feature, const char* field);

Color depthColor(const OGRFeature& feature, const PortrayalSettings& settings, double safetyContour);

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

bool renderedLayer(std::string_view name);

Style styleFor(std::string_view name, const OGRFeature& feature, const PortrayalSettings& settings, double safetyContour);

struct GeosContext {
    GEOSContextHandle_t handle{GEOS_init_r()};

    GeosContext();
    ~GeosContext() { GEOS_finish_r(handle); }
    GeosContext(const GeosContext&) = delete;
    GeosContext& operator=(const GeosContext&) = delete;
};

struct GeosDeleter {
    GEOSContextHandle_t handle;
    void operator()(GEOSGeometry* geometry) const { GEOSGeom_destroy_r(handle, geometry); }
};
using Shape = std::unique_ptr<GEOSGeometry, GeosDeleter>;

Point referenceCoordinates(GDALDataset& dataset, const std::stop_token& stop);

std::uint32_t usageBand(const std::string& name, double intu);

inline constexpr std::array<double, 7> defaultScales{20'000, 3'000'000, 700'000, 180'000, 45'000, 15'000, 5'000};

inline constexpr std::array<std::string_view, 17> aidAssociationSources{
    "BOYLAT", "BOYCAR", "BOYISD", "BOYSAW", "BOYSPP", "BOYINB", "BCNLAT", "BCNCAR", "BCNISD", "BCNSAW",
    "BCNSPP", "LITFLT", "LITVES", "LNDMRK", "OFSPLF", "MORFAC", "TOPMAR"};

// Point classes that decide whether a mark stays over terrain as a buoy or
// a lighthouse. A lighthouse is a light on a landmark or building that is
// neither a buoy nor a beacon.
enum class ReliefAid : unsigned { floating, beacon, light, structure };

inline constexpr std::array<std::string_view, 17> reliefAidSources{
    "BOYLAT", "BOYCAR", "BOYISD", "BOYSAW", "BOYSPP", "BOYINB", "BCNLAT", "BCNCAR", "BCNISD", "BCNSAW",
    "BCNSPP", "LITFLT", "LITVES", "MORFAC", "LIGHTS", "LNDMRK", "BUISGL"};

std::optional<ReliefAid> reliefAid(std::string_view name, const OGRFeature& feature);

constexpr unsigned reliefAidBit(ReliefAid aid) { return 1U << static_cast<unsigned>(aid); }

std::uint64_t longNameIdentity(std::string_view name);

std::optional<Point> associationAnchor(const OGRGeometry* geometry);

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
    explicit BasicPortrayalSpool(const std::filesystem::path& directory, std::stop_token stop);

    void addLabel(const LabelCandidate& label);

    void addSounding(const Sounding& sounding);

    void addObstacle(const DepthObstacle& obstacle);

    [[nodiscard]] Point maxObstacle() const { return maxObstacle_; }

    bool firstBuoy(Point point) {
        buoy_.run(point.x, point.y);
        return sqlite3_changes(db_.get()) != 0;
    }

    void linkAid(std::uint64_t child, std::uint64_t parent);

    std::optional<std::uint64_t> aidSupport(std::uint64_t child);

    void recordSupportBody(Point anchor, const VisibilityMetadata& visibility) {
        supportBody_.run(visibility.feature, anchor.x, anchor.y,
            std::span(reinterpret_cast<const std::uint8_t*>(&visibility), sizeof(visibility)));
    }

    VisibilityMetadata supportBody(std::uint64_t feature, Point anchor);

    void recordAidAnchor(Point point, bool topmark, std::uint64_t feature) {
        aidAnchor_.run(point.x, point.y, topmark, feature);
    }

    std::uint64_t colocatedBuoy(Point point, std::uint64_t topmark);

    void recordReliefAid(Point point, ReliefAid aid) { reliefAid_.run(point.x, point.y, static_cast<int>(aid)); }

    unsigned reliefAids(Point point);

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

    [[nodiscard]] std::size_t soundingCount() const;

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

    std::optional<Point> pointAt(std::int64_t x, std::int64_t y);

    void clearBoxes() { portrayal_sqlite::execute(db_.get(), "DELETE FROM occupiedIndex; DELETE FROM occupiedBoxes"); }

    bool occupy(Bounds bounds, bool checkOverlap);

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
                const PortrayalSettings& settings, double safetyContour, bool inland, const TileSink& sink = {});

    void linkAid(std::uint64_t child, std::uint64_t parent) { store_.linkAid(child, parent); }

    void recordAidAnchor(std::string_view name, const OGRGeometry* geometry, std::uint64_t id) {
        if (const auto point = associationAnchor(geometry)) store_.recordAidAnchor(*point, name == "TOPMAR", id);
    }

    void recordReliefAid(std::string_view name, const OGRFeature& feature);

    void recordAidSupportBody(std::string_view name, const OGRFeature& feature, std::uint64_t id);

    void read(std::string_view name, const OGRFeature& feature, std::uint32_t sourceRecord);

    Chart finish();

    static std::uint64_t featureLongName(const OGRFeature& feature) {
        const auto index = enc_codes::fieldIndex(feature, "LNAM");
        return index < 0 ? 0 : longNameIdentity(feature.GetFieldAsString(index));
    }

private:
    static std::uint32_t sourceScale(const OGRFeature& feature);

    VisibilityMetadata pointVisibility(std::string_view name, const OGRFeature& feature, std::uint64_t id);

    std::uint32_t nextLayoutGroup();

    static void markAnnotation(Tile& tile, std::uint32_t group, std::uint32_t first, LayoutKind kind,
                               VisibilityMetadata visibility, float rank = 0, bool movable = false);

    std::optional<Point> labelAnchor(const OGRGeometry& geometry);

    void readLabel(std::string_view name, const OGRGeometry& geometry, const OGRFeature& feature, bool hasBody);

    void drawLabels();

    struct TileKey {
        Pass pass;
        double limit;
        int x;
        int y;
        ChartLayer layer;
        SoundingUnit soundingUnit;
        auto operator<=>(const TileKey&) const = default;
    };
    std::optional<Point> project(double longitude, double latitude) const;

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

    double geometryLimit(std::string_view name, const OGRFeature& feature, const Style& style) const;

    void spillTile(std::map<TileKey, Tile>::iterator entry);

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

    void selectFeature(std::uint32_t sourceRecord, float sourceDepth = 0);

    static void append(Tile& tile, Point world, Point offset, Color color);

    static void quad(Tile& tile, Point start, Point end, Point a, Point b, Point c, Point d, Color color);

    void stroke(Point start, Point end, Pass pass, double cutoff, float width, Color color);

    static std::span<const double> dashPattern(LinePattern pattern);

    void patternedLine(const OGRLineString& ring, const Style& style, double cutoff,
                       std::span<const double> pattern);

    void line(const OGRLineString& ring, const Style& style, double cutoff);

    bool projectRing(OGRPolygon& polygon, const OGRLinearRing& ring) const;

    Shape projectPolygon(const OGRPolygon& source) const;

    void gatherCoverage(const OGRGeometry& geometry, double category);

    void fill(const GEOSGeometry* area, Pass pass, Color color, double cutoff, bool repair = true);

    void addTriangles(const GEOSGeometry* geometry, Pass pass, Color color, double cutoff);

    static void pixelTriangle(Tile& tile, Point point, Point a, Point b, Point c, Color color);

    static void pixelBox(Tile& tile, Point point, double x, double y, double w, double h, Color color) {
        quad(tile, point, point, {x, y}, {x, y + h}, {x + w, y}, {x + w, y + h}, color);
    }

    static void pixelStroke(Tile& tile, Point point, Point a, Point b, double width, Color color);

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

    static std::optional<DepthDigits> depthDigits(double metres, SoundingUnit unit);

    static int depthDigitsWidth(const DepthDigits& digits);

    static void drawDepthGlyph(Tile& tile, Point point, Point offset, const DepthGlyph& glyph, Color color);

    static double depthText(Tile& tile, Point point, double depth, double baseline, Color color);

    double drawDepthLabel(Pass pass, double cutoff, Point point, double depth, double baseline,
                          VisibilityMetadata visibility);

    void drawSounding(Tile& tile, const Sounding& sounding) const;

    static Bounds soundingTextOffsets(const Sounding& sounding);

    static bool depthTextCollision(Point sounding, Bounds text, Point obstacle, Bounds footprint,
                                   double farthest, double closest);

    void addSounding(const OGRPoint& point, Point projected, const OGRFeature& feature);

    void drawSoundings();

    static bool hasCode(const OGRFeature& feature, const char* field, int expected);

    static int firstCode(const OGRFeature& feature, const char* field);

    static std::vector<Color> aidColors(const OGRFeature& feature);

    static Point polar(double bearing, double radius, Point origin = {}) {
        const double angle = bearing * (std::numbers::pi / 180.0);
        return {origin.x + std::sin(angle) * radius, origin.y + std::cos(angle) * radius};
    }

    static void pixelDisc(Tile& tile, Point point, Point center, double radius, Color tint);

    static void pixelArc(Tile& tile, Point point, Point center, double radius, double start, double sweep,
                         double width, Color tint, bool dashed = false);

    static void pixelPolygon(Tile& tile, Point point, std::span<const Point> polygon, Color tint);

    static void pixelOutline(Tile& tile, Point point, std::span<const Point> polygon,
                             double width, Color tint);

    static double colorAxis(Point point, int pattern);

    static std::vector<Point> clipColorBand(std::span<const Point> polygon, int pattern,
                                            double boundary, bool lower);

    static void paintAidBody(Tile& tile, Point point, std::initializer_list<Point> corners,
                             const OGRFeature& feature);

    static void drawBuoy(Tile& tile, Point point, const OGRFeature& feature);

    static void drawBeacon(Tile& tile, Point point, const OGRFeature& feature);

    static void drawTopmark(Tile& tile, Point point, const OGRFeature& feature, bool attached);

    static void lightLeg(Tile& tile, Point point, double direction, double length);

    std::uint32_t drawLight(Tile& tile, Point point, const OGRFeature& feature, std::uint32_t firstBodyVertex);

    static void drawAnchor(Tile& tile, Point point);

    static void drawLandmark(Tile& tile, Point point, const OGRFeature& feature);

    static void drawHazard(Tile& tile, Point point, Mark mark, const OGRFeature& feature);

    void drawMark(Point point, Mark mark, const OGRFeature& feature);

    std::optional<ReliefKind> reliefKind(Point point, Mark mark, const OGRFeature& feature);

    static std::optional<double> hazardDepth(const OGRFeature& feature) {
        if (hasCode(feature, "QUASOU", 2) || hasCode(feature, "QUASOU", 5)) return std::nullopt;
        return number(feature, "VALSOU");
    }

    void drawDepthContourLabel(const OGRLineString& line, const OGRFeature& feature);

    void drawArea(const OGRPolygon& polygon, const OGRFeature& feature, const Style& style, double cutoff);

    void readGeometry(const OGRGeometry& geometry, std::string_view name,
                      const OGRFeature& feature, const Style& style);

    Chart chart_;
    std::stop_token stop_;
    GeosContext geos_;
    const PortrayalSettings& settings_;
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
} // namespace basic_enc_detail

using namespace basic_enc_detail;

} // namespace chart
