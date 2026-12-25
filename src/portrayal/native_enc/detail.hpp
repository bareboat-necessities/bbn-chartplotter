/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "platform/files.hpp"
#include "portrayal/native_enc/scan.hpp"
#include "portrayal/osea_density.hpp"
#include "portrayal/point_fields.hpp"
#include "charts/chart_viewport.hpp"
#include "enc/chart_row.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/osea.hpp"
#include "enc/s57_crosswalk.hpp"
#include "portrayal/area_geometry_cache.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/chart_projection.hpp"
#include "portrayal/feature_info.hpp"
#include "portrayal/feature_names.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "portrayal/safety_edges.hpp"
#include "cache/cache_file.hpp"

// Mapbox Earcut v2.2.4, commit 4811a2b69b91f6127a75e780de6e2113609ddabb (ISC).
#include "third_party/mapbox/earcut.hpp"

#include <gdal_priv.h>
#include <geos_c.h>
#include <ogrsf_frmts.h>
#include <sqlite3.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>


namespace chart {
namespace native_enc_detail {
using Color = std::uint32_t;

// Day colors from the IHO S-101 2.1.0 portrayal catalog's daySvgStyle.css.
inline constexpr Color no_data = rgba(147, 174, 187);
inline constexpr Color land_fill = rgba(191, 190, 143);
inline constexpr Color land_feature = rgba(141, 100, 46);
inline constexpr Color coastline = rgba(76, 91, 99);
inline constexpr Color contour = rgba(118, 140, 151);
inline constexpr Color deep_water = rgba(201, 237, 255);
inline constexpr Color shallow_water = rgba(97, 183, 255);
inline constexpr Color intertidal = rgba(88, 175, 156);
inline constexpr Color regulation = rgba(192, 69, 209);
inline constexpr Color general = rgba(0, 0, 0);

inline constexpr double degree = std::numbers::pi / 180;
inline constexpr std::size_t chart1_repeat_limit = 100'000;

using XY = Projection::Position;

class Bounds {
public:
    void include(XY point);

    [[nodiscard]] bool empty() const {
        return bounds_.min_x > bounds_.max_x || bounds_.min_y > bounds_.max_y;
    }

    [[nodiscard]] ChartBounds frame() const;

private:
    static constexpr float infinity_ = std::numeric_limits<float>::infinity();
    ChartBounds bounds_{infinity_, infinity_, -infinity_, -infinity_};
};

bool finite(XY point);

class ProjectFeature : public OGRDefaultGeometryVisitor {
public:
    explicit ProjectFeature(const Projection& projection) : projection_(projection) {}
    using OGRDefaultGeometryVisitor::visit;

    void visit(OGRPoint* point) override;

    bool valid{true};

private:
    const Projection& projection_;
};

using MarkAttributes = decltype(EncPoint::attributes);

// Adds an S-101 attribute as the rules expect it. Repeated texts are numbered.
void append_native(MarkAttributes& output, std::string_view prefix, const FeatureAttribute& field);

inline std::optional<double> number(const ChartRow& feature, Field field) { return feature.number(field); }

inline std::string_view text_field(const ChartRow& feature, Field field) { return feature.text(field); }

// The producer's smallest display scale as a denominator, or zero.
double minimum_scale(const ChartRow& feature);

float feature_scale_limit(const ChartRow& feature);

// Record identity and spatial links, which no rule or inspector shows.
bool record_field(std::string_view name);

// The feature's name in the letters that the chart font draws.
std::string feature_name(const ChartRow& feature, std::string_view language);

bool visible_on_dates(const ChartRow& feature, const std::optional<PortrayalDateRange>& selection);

Color depth_color(const ChartRow& feature, const PortrayalSettings& settings, double safety_contour);

enum class Pass : std::size_t {
    water, land, structures, boundaries, hazards, count
};

struct PositionedSymbol {
    std::string_view glyph;
    double rotation{};
    double offset_x{};
    double offset_y{};
    float max_scale{};
    SoundingUnit depth_unit{SoundingUnit::any};
    bool display_base{};
    bool unbounded_base{};
};

struct PositionedText {
    std::string_view label;
    double offset_x{};
    double offset_y{-3.51};
    int font_size{10};
    int horizontal{1};
    int vertical{2};
    bool magenta{};
    float max_scale{};
    SoundingUnit depth_unit{SoundingUnit::any};
    std::optional<XY> anchor{}; // Of text that the producer placed away from its feature.
    double rotation{};
};

struct PositionedFill {
    std::string_view name;
    float max_scale{};
};

struct PlaceName {
    std::optional<XY> anchor;
    std::vector<XY> repeats;
    double extent{-1.0};

    bool consider(XY position, double size);

    void repeat(XY position, double spacing);
};

int fairway_sections(double span, double spacing);

inline constexpr double fairway_label_spacing_mm = 65.0;

// OSEA can carry just the axis of a route or the edge of a zone.
// These S-101 rules require a surface.
bool osea_route_area(std::string_view acronym);

bool geographic_name_class(std::string_view acronym);

std::string catalogue_text_instruction(const PositionedText& text);

struct ApproximateBoundary {
    std::set<SourceSegment> segments;
    std::vector<Chart1Stroke> strokes;
};

struct Style {
    Color fill{};
    Color edge{};
    Pass pass{Pass::boundaries};
    bool surface_symbol{};
    double width_mm{};
    std::string_view complex_line{};
    std::string_view pattern_fill{};
    bool dashed{};
    std::vector<Chart1Stroke> catalogue_strokes{};
    std::vector<PositionedFill> catalogue_fills{};
    std::vector<PositionedSymbol> catalogue_symbols{};
    std::vector<PositionedText> catalogue_text{};
    const ApproximateBoundary* approximate_boundary{};
    const std::set<SourceSegment>* masked{};
    PlaceName* place_name{};
    const OseaBankDensity* banks{};
    float max_scale{};
    float fill_max_scale{};
};

using CatalogueCommands = std::array<std::vector<std::string>, soundingUnits.size()>;

Color chart_one_color(std::string_view token, const Chart1Patterns* patterns = nullptr);

Style chart_one_style(const ChartRow& feature, const Chart1Patterns* patterns);

Style style_for(std::string_view acronym, const ChartRow& feature, const Chart1Patterns* patterns,
                const PortrayalSettings& settings, double safety_contour);

std::optional<double> numeric_token(std::string_view value);

std::string_view take_token(std::string_view& input, char delimiter);

std::uint32_t list_flags(const ChartRow& feature, Field field);

Chart1Stroke simple_stroke(std::string_view token);

Style expand_catalogue_commands(const Chart1Patterns& patterns, std::span<const std::string> commands,
                                Pass pass, bool shallow_pattern, bool contour_label,
                                SoundingUnit depth_unit = SoundingUnit::any);

class Geos {
public:
    Geos();

    ~Geos() { GEOS_finish_r(context); }
    Geos(const Geos&) = delete;
    Geos& operator=(const Geos&) = delete;

    const GEOSContextHandle_t context;
};

struct GeosDeleter {
    GEOSContextHandle_t context;
    void operator()(GEOSGeometry* geometry) const {
        GEOSGeom_destroy_r(context, geometry);
    }
};
using GeosGeometry = std::unique_ptr<GEOSGeometry, GeosDeleter>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;

using ApproximateEdges = std::unordered_map<int, std::vector<SourceSegment>>;

ApproximateEdges index_approximate_edges(GDALDataset& dataset);

// The standards keep positional quality on spatial records. Each point feature references one.
using NodeQualities = std::unordered_map<int, std::uint8_t>;

NodeQualities index_node_qualities(GDALDataset& dataset);

std::uint8_t linked_node_quality(const ChartRow& feature, const NodeQualities& qualities,
                                 const EncTopology* topology);

std::set<SourceSegment> linked_approximate_segments(const ChartRow& feature, const ApproximateEdges& edges,
                                                   const EncTopology* topology);

bool underwater_hazard(std::string_view acronym);

void checkPortrayalStop(std::stop_token stop);

class VertexBatch {
public:
    void spillTo(std::filesystem::path path, std::size_t* remaining, std::optional<StagedFile>* spill = nullptr);

    void push_back(ChartVertex vertex);

    void append(std::span<const ChartVertex> vertices);

    [[nodiscard]] std::size_t size() const { return size_; }

    std::vector<ChartVertex> take() { return std::move(vertices_); }

    void replay(const std::function<void(std::span<const ChartVertex>)>& consume, std::stop_token stop);

private:
    void flush();

    // Both triangle and line batches must end at primitive boundaries.
    static constexpr std::size_t batchSize = AreaGeometryCache::chunkVertices;
    static constexpr std::size_t batchBytes = batchSize * sizeof(ChartVertex);
    std::size_t* remaining_{};
    std::optional<StagedFile>* spill_{};
    std::vector<std::vector<ChartVertex>> prefix_;
    std::vector<ChartVertex> vertices_;
    std::filesystem::path path_;
    std::ofstream stream_;
    std::size_t size_{};
};

struct DepthArea {
    struct PreparedDeleter {
        GEOSContextHandle_t context;
        void operator()(const GEOSPreparedGeometry* prepared) const {
            GEOSPreparedGeom_destroy_r(context, prepared);
        }
    };
    using Prepared = std::unique_ptr<const GEOSPreparedGeometry, PreparedDeleter>;
    GeosGeometry shape;
    double minimum;
    Prepared prepared;

    DepthArea(GeosGeometry area, double depth)
        : shape(std::move(area)), minimum(depth), prepared(nullptr, PreparedDeleter{shape.get_deleter().context}) {}
    bool crosses(const GEOSGeometry* hazard, bool is_point);
};

class DepthSpool {
public:
    DepthSpool(const std::filesystem::path& path, GEOSContextHandle_t context, std::stop_token stop);

    void add(const GEOSGeometry* shape, double depth);

    std::optional<double> deepest(const GEOSGeometry* hazard);

private:
    using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

    [[noreturn]] void fail() const;

    void check(int status) const { if (status != SQLITE_OK) fail(); }
    void execute(const char* sql) const { check(sqlite3_exec(database_.get(), sql, nullptr, nullptr, nullptr)); }

    Statement prepare(const char* sql) const;

    void complete(sqlite3_stmt* statement) const;

    std::optional<std::array<double, 4>> envelope(const GEOSGeometry* shape) const;

    GEOSContextHandle_t context_;
    std::stop_token stop_;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_{nullptr, sqlite3_close};
    Statement writeShape_{nullptr, sqlite3_finalize};
    Statement writeExtent_{nullptr, sqlite3_finalize};
    Statement query_{nullptr, sqlite3_finalize};
    Statement readShape_{nullptr, sqlite3_finalize};
    // Nearby hazards repeatedly hit the same depth bands. Keep a small,
    // bounded set of decoded areas and their lazy predicate indexes.
    std::array<std::optional<std::pair<sqlite3_int64, DepthArea>>, 8> recentAreas_;
};

class SurroundingDepths {
public:
    explicit SurroundingDepths(GEOSContextHandle_t context) : context_(context) {}

    void area(GeosGeometry shape, double minimum);

    void spillTo(const std::filesystem::path& path, std::stop_token stop) {
        spoolPath_ = path;
        stop_ = stop;
    }

    void completeIndex() {
        indexed_ = true;
    }

    void annotateSpilled(EncPoint& point, const GEOSGeometry* shape);

    void hazard(GeosGeometry shape, std::size_t symbol) {
        hazards_.push_back({std::move(shape), symbol});
    }

    void apply(std::vector<EncPoint>& points);

private:
    static bool stated(const EncPoint& point);
    static void annotate(EncPoint& point, double minimum);

    struct Hazard { GeosGeometry shape; std::size_t symbol; };

    static void collect(void* item, void* user) {
        static_cast<std::vector<DepthArea*>*>(user)->push_back(static_cast<DepthArea*>(item));
    }

    GEOSContextHandle_t context_;
    std::vector<DepthArea> areas_;
    std::vector<Hazard> hazards_;
    std::filesystem::path spoolPath_;
    std::stop_token stop_;
    std::unique_ptr<DepthSpool> spool_;
    bool indexed_{};
};

// What an S-101 feature's associations add to its mark: the text that the
// producer placed, the structure that carries it, and the information types
// that the rules read. The mark then no longer needs the rest of the cell.
class NativeAssociations {
public:
    NativeAssociations(const ChartRecordSource& records, const Projection& projection, std::string_view language,
                       std::stop_token stop);

    void attach(EncPoint& point, const ChartFeature& feature) const;

private:
    // Null when unknown or ambiguous.
    [[nodiscard]] const std::string* structure(const std::string& equipment) const;

    std::unordered_map<std::string, MarkAttributes> information_;
    std::unordered_map<std::string, MarkAttributes> placements_;
    std::unordered_map<std::string, std::vector<std::string>> texts_; // The placements of each feature.
    std::unordered_map<std::string, std::string> structures_;         // By their equipment. Empty when ambiguous.
    std::unordered_set<std::string> belowName_; // Equipment whose text follows the name of its structure.
};

class GeometryReader {
public:
    explicit GeometryReader(Projection projection, EncCellLayout* layout,
                            const Chart1Patterns* patterns, double metres_per_mm, double line_metres_per_mm,
                            const PortrayalSettings& settings, double safety_contour,
                            const ApproximateEdges& approximate_edges, const NodeQualities& node_qualities,
                            const EncSceneConsumer* consumer = nullptr,
                            const std::filesystem::path& workspace = {}, const EncTopology* topology = nullptr,
                            std::stop_token stop = {}, AreaGeometryCache* areaGeometry = nullptr,
                            EncOrigin origin = {});

    void associate(const NativeAssociations* associations) { associations_ = associations; }

    void indexDepthAreas(const ChartRow& feature);

    void completeDepthIndex() { surrounding_depths_.completeIndex(); }

    void read_buoyage_systems(OGRLayer& layer);

    void read(std::string_view acronym, const ChartRow& feature, std::uint32_t source_record);

    void add_safety_boundary(const OGRLineString& source, bool dashed);

    void inspect(std::string_view source_cell, std::string_view acronym, const ChartRow& feature,
                 bool include_extent = false);

    void include_coverage(const OGRGeometry& geometry, int category);

    EncScene finish(std::stop_token stop = {}) &&;

private:
    using Batches = std::array<VertexBatch, static_cast<std::size_t>(Pass::count)>;

    struct DeferredHazard {
        ChartRow feature;
        std::size_t first_point;
        std::size_t end_point;
        int primitive;
    };

    void addDepthArea(const OGRGeometry& geometry, double minimum);

    ApproximateBoundary approximate_boundary(const ChartRow& source, const EncPoint& source_attributes,
                                             int primitive, bool safety_line = false);

    void resolve_catalogue_style(const EncPoint& feature, int primitive, CatalogueCommands& commands,
                                 Style& style, bool safety_line = false);

    void paint_deferred_hazards();

    // Draws the text that an S-101 producer placed, once for all parts of the
    // geometry. Returns whether it includes the given name.
    bool placed_text(Style& style, const ChartRow& feature, std::string_view acronym, std::string_view name = {});

    void record_coverage(const OGRPolygon& source, bool included);

    static std::vector<ChartVertex> flatten(Batches& batches, std::vector<ChartVertex> strokes = {});

    XY project(const OGRLineString& geometry, int index) const {
        return projection_(geometry.getX(index), geometry.getY(index));
    }

    void read_geometry(const OGRGeometry& geometry, std::string_view acronym,
                       const ChartRow& feature, const Style& style, bool collect_hazards = true);

    void contour(const OGRLineString& curve, const ChartRow& feature, const Style& style, double depth);

    void point(const OGRPoint& geometry, std::string_view acronym, const ChartRow& feature);

    EncPoint feature_point(XY position, std::string_view acronym, const ChartRow& feature) const;

    std::optional<int> legacyBuoyageSystem(const OGRGeometry& geometry) const;

    void symbol(XY position, std::string_view acronym, const ChartRow& feature, GeosGeometry shape);

    void emitPoint(EncPoint point) {
        if (consumer_ && !bufferPoints_) consumer_->point(std::move(point));
        else scene_.points.push_back(std::move(point));
    }

    void add_chart_instruction(XY position, const ChartRow& feature, std::string instruction,
                               bool catalogue_text = false, float max_scale = 0,
                               std::string_view place_name = {}, std::string_view place_class = {},
                               SoundingUnit depth_unit = SoundingUnit::any, bool display_base = false,
                               bool unbounded_base = false);

    void catalogue_marks(XY center, const ChartRow& feature, const Style& style, std::string_view acronym);

    // Draws an OSEA object that has no S-101 class.
    void community_object(std::string_view type, const ChartRow& feature, const OGRGeometry& geometry,
                          std::optional<XY> position);

    void line(const OGRLineString& source, const Style& style);

    void line_run(const OGRLineString& source, const Style& style);

    void motif(XY location, const std::string& glyph, float max_scale, double metres_per_mm, double rotation = 0,
               std::optional<ChartBounds> clip = std::nullopt, SymbolClipTriangle triangle = {});

    void stroke_segment(XY start, XY end, Color color, double width, float max_scale);

    void line_stroke(const OGRLineString& source, const Chart1Stroke& stroke, float feature_limit,
                     Color override_color = 0);

    void hazard_line(const OGRLineString& source, std::string_view acronym,
                     const ChartRow& feature);

    void polygon(const OGRPolygon& source, std::string_view acronym, const ChartRow& feature,
                 const Style& style);

    std::optional<OGRPolygon> projectPolygon(const OGRPolygon& source) const;

    bool coincides_with_coverage(const OGRLinearRing& ring) const;

    bool add_projected_ring(OGRPolygon& polygon, const OGRLinearRing& source, bool match_vertices = false) const;

    const AreaGeometryCache::Digest& areaGeometryDigest() {
        if (!areaDigest_) areaDigest_ = AreaGeometryCache::digest(current_geometry_);
        return *areaDigest_;
    }

    VertexBatch& areaOutput(const Style& style) {
        return (deferredPaint_ ? deferredTriangles_ : triangles_)[static_cast<std::size_t>(style.pass)];
    }

    void fill_and_symbol(const OGRPolygon& polygon, std::string_view acronym,
                         const ChartRow& feature, const Style& style, const AreaGeometryCache::Digest* digest,
                         std::size_t component, bool replayed);

    // Try the exact directed-edge certificate before recursively clipping a
    // medium shoreline. Keep the smaller bound for the GEOS fallback.
    static constexpr int min_certified_coordinates = 4;
    static constexpr int max_certified_coordinates = 4096;
    static constexpr int max_area_part_coordinates = 512;

    bool append_area_triangles(const GEOSGeometry* area, Color color, float max_scale, VertexBatch& output,
                               const AreaGeometryCache::Digest* digest, std::size_t component);

    GeosGeometry clip_area(const GEOSGeometry* area, const chart::Bounds& bounds) const;

    bool append_certified_area(const GEOSGeometry* area, unsigned coordinate_count, Color color,
                               float max_scale, VertexBatch& output);

    bool triangulate_area_part(const GEOSGeometry* area, Color color, float max_scale,
                               VertexBatch& output, unsigned level);

    void fairway_area_labels(const OGRPolygon& polygon, const GEOSGeometry* shape, PlaceName& name) const;

    void patterned_fill(const OGRPolygon& polygon, const Chart1Fill& pattern, float max_scale);

    void place_symbol(GeosGeometry shape, const GeosGeometry& location,
                      std::string_view acronym, const ChartRow& feature);

    void for_each_triangle(const GEOSGeometry* triangulation, const auto& emit) {
        const auto ctx = geos_.context;
        const auto type = GEOSGeomTypeId_r(ctx, triangulation);
        if (type == GEOS_POLYGON) {
            const auto* ring = GEOSGetExteriorRing_r(ctx, triangulation);
            const auto* coordinates = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
            unsigned int size{};
            if (!coordinates || !GEOSCoordSeq_getSize_r(ctx, coordinates, &size) || size != 4) {
                return;
            }
            std::array<XY, 3> positions{};
            for (unsigned int i = 0; i < positions.size(); ++i) {
                if (!GEOSCoordSeq_getXY_r(ctx, coordinates, i, &positions[i].x, &positions[i].y) ||
                    !finite(positions[i])) {
                    return;
                }
            }
            emit(positions);
        } else if (type == GEOS_GEOMETRYCOLLECTION || type == GEOS_MULTIPOLYGON) {
            for (int i = 0, count = GEOSGetNumGeometries_r(ctx, triangulation); i < count; ++i) {
                for_each_triangle(GEOSGetGeometryN_r(ctx, triangulation, i), emit);
            }
        }
    }

    void append_triangles(const GEOSGeometry* triangulation, Color color, float max_scale,
                          VertexBatch& output);

    ChartVertex vertex(XY point, Color color, float max_scale) const {
        return {.x = static_cast<float>(point.x), .y = static_cast<float>(point.y),
                .color = color, .max_scale = max_scale, .source_record = source_record_};
    }

    Projection projection_;
    std::span<const std::uint8_t> current_geometry_;
    bool community_{};
    OseaWaterwayNames waterwayNames_;
    std::uint32_t source_record_{};
    std::vector<std::pair<int, std::unique_ptr<OGRGeometry>>> buoyage_systems_;
    Geos geos_;
    SurroundingDepths surrounding_depths_;
    Bounds coverage_;
    Bounds geometry_bounds_;
    Batches triangles_;
    Batches lines_;
    Batches deferredTriangles_;
    Batches deferredLines_;
    VertexBatch strokes_;
    VertexBatch deferredStrokes_;
    EncScene scene_;
    EncCellLayout* layout_;
    const Chart1Patterns* patterns_;
    double metres_per_mm_;
    double line_metres_per_mm_;
    const PortrayalSettings& settings_;
    double safety_contour_;
    const ApproximateEdges& approximate_edges_;
    const NodeQualities& node_qualities_;
    const EncSceneConsumer* consumer_;
    std::size_t remainingBatchBytes_{};
    const EncTopology* topology_;
    const NativeAssociations* associations_{};
    std::stop_token stop_;
    AreaGeometryCache* areaGeometry_{};
    EncOrigin origin_{};
    std::optional<AreaGeometryCache::Digest> areaDigest_;
    std::size_t polygonComponent_{};
    std::filesystem::path area_triangle_file_;
    std::optional<StagedFile> areaSpill_;
    std::size_t areaBufferBytes_{};
    bool bufferPoints_{};
    bool deferredPaint_{};
    std::unordered_set<std::string> unsupported_geometry_rules_;
    std::unordered_set<std::string> fallback_classes_;
    std::vector<DeferredHazard> deferred_hazards_;
    std::size_t catalogue_geometries_{};
    std::size_t fallback_geometries_{};
    std::size_t rejected_polygons_{};
};

bool drawable_layer(std::string_view name);

class SectorLightRelationships {
public:
    explicit SectorLightRelationships(EncTopology* topology) : topology_(topology) {}

    static bool considers(std::string_view acronym);

    void observe(std::string_view acronym, const ChartRow& feature);

    void apply(std::span<EncPoint> points, std::string_view cell) const;

private:
    static bool equipment(std::string_view acronym) {
        return acronym == "LIGHTS" || acronym == "FOGSIG" || acronym == "RADRFL" || acronym == "RETRFL" ||
               acronym == "DAYMAR";
    }

    using Associations = std::unordered_map<std::string, std::string>;

    void assign(bool range, std::string_view member, std::string_view owner);

    std::optional<std::string> owner(bool range, std::string_view member) const;

    EncTopology* topology_;
    Associations structures_;
    Associations ranges_;
};

EncScene readEncodedRecords(GDALDataset* input, EncCellLayout* layout, const Chart1Patterns* patterns,
                            const PortrayalSettings& settings, bool feature_info, const ChartRecordSource& records,
                            std::stop_token stop, const EncSceneConsumer* output = nullptr,
                            const std::filesystem::path& workspace = {}, AreaGeometryCache* areaGeometry = nullptr);
} // namespace native_enc_detail

using namespace native_enc_detail;

} // namespace chart
