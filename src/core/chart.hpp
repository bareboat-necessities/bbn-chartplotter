/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart_layers.hpp"
#include "core/tile_vertices.hpp"
#include "core/scale_visibility.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace chart {

struct Point {
    double x{};
    double y{};

    bool operator==(const Point&) const = default;
};

struct Bounds {
    double west{std::numeric_limits<double>::infinity()};
    double south{std::numeric_limits<double>::infinity()};
    double east{-std::numeric_limits<double>::infinity()};
    double north{-std::numeric_limits<double>::infinity()};

    [[nodiscard]] bool valid() const {
        return std::isfinite(west) && std::isfinite(south) && std::isfinite(east) &&
               std::isfinite(north) && west <= east && south <= north;
    }
    void include(Point point) {
        west = std::min(west, point.x);
        south = std::min(south, point.y);
        east = std::max(east, point.x);
        north = std::max(north, point.y);
    }
    void merge(Bounds other) {
        if (other.valid()) {
            include({other.west, other.south});
            include({other.east, other.north});
        }
    }
    [[nodiscard]] bool intersects(Bounds other) const {
        return west <= other.east && east >= other.west && south <= other.north && north >= other.south;
    }
    [[nodiscard]] bool contains(Bounds other) const {
        return west <= other.west && other.east <= east && south <= other.south && other.north <= north;
    }
    [[nodiscard]] Point center() const {
        return {(west + east) * 0.5, (south + north) * 0.5};
    }

    bool operator==(const Bounds&) const = default;
};

constexpr double worldWidth = 40075016.68557849;
constexpr double metersPerDegree = worldWidth / 360.0;
constexpr double maximumLatitude = 85.0511287798066;

inline Point mercator(double longitude, double latitude) {
    constexpr double radians = 0.017453292519943295;
    return {longitude * metersPerDegree,
            std::asinh(std::tan(std::clamp(latitude, -maximumLatitude, maximumLatitude) * radians)) *
                metersPerDegree / radians};
}

constexpr std::uint32_t color(unsigned r, unsigned g, unsigned b, unsigned a = 255) {
    return (a << 24U) | (b << 16U) | (g << 8U) | r;
}

// Catalogue charts store palette tokens instead of display colors: red 1,
// green 2, the token's index in blue and the feature's own alpha. The renderer
// looks tokens up in the symbol atlas's palette, so chart geometry, the mesh
// cache and GPU buffers are the same for the day, dusk and night palettes.
inline constexpr std::size_t paletteTokenCount = 256;
// Reserved for unsounded community water. Keep chart.vert in sync.
inline constexpr unsigned communityWaterPaletteIndex = 250;
inline constexpr unsigned basemapWaterPaletteIndex = 251;
inline constexpr unsigned basemapLandPaletteIndex = 252;
inline constexpr unsigned basemapInlandWaterPaletteIndex = 253;
inline constexpr unsigned basemapCoastlinePaletteIndex = 254;

constexpr std::uint32_t paletteToken(std::uint32_t index, std::uint32_t alpha = 255) {
    return color(1, 2, index, alpha);
}

// Subsets of a tile that stay visible over terrain. Buoys include their
// moored light floats and light vessels, and the lights and topmarks they carry.
// Lighthouses are lit landmarks and buildings, with their lights.
enum class ReliefKind : std::uint8_t { area, geographicLabel, buoy, lighthouse };

enum class LayoutKind : std::uint8_t { none, aid, symbol, navigationText, sounding, name, berthName, text, geometry };

struct LayoutRange {
    // For world-size dependent geometry only, this is a 1-based index into
    // the tile's optional controlling symbols. Other ranges use a layout ID.
    std::uint32_t group{};
    std::uint32_t firstVertex{};
    std::uint32_t vertexCount{};
    float rank{};
    LayoutKind kind{};
    bool movable{};
    VisibilityMetadata visibility{};
};

struct VisibilityController {
    Point anchor;
    VisibilityMetadata visibility;
    // Co-located primary support for a sector whose light and support glyphs
    // can both fall outside the resident mesh page.
    VisibilityMetadata support{};

    bool operator==(const VisibilityController&) const = default;
};

struct ReliefRange {
    ReliefKind kind;
    std::uint32_t firstVertex;
    std::uint32_t vertexCount;
};

// Nonzero record numbers index the exact ingested dataset, in record order.
// The sounding anchor is the first vertex's projected position.
struct FeatureRange {
    std::uint32_t record;
    std::uint32_t firstVertex;
    std::uint32_t vertexCount;
    float soundingDepth;
};

// Paint order of the tiles that fill a chart's data coverage: M_COVR data
// coverage less its no-data areas, triangulated and drawn opaque beneath
// everything else of the chart. Composition uses these as exact coverage.
inline constexpr std::uint32_t coverageTileOrder = 0;

// A tile is a contiguous batch of triangles with a shared local origin, paint
// order and zoom threshold. Paint orders increase from background to foreground.
struct Tile {
    Point origin;
    Bounds bounds;
    std::uint32_t order{};
    float maxMetersPerPixel{}; // Maximum ground metres per portrayal pixel. Zero means unbounded.
    TileVertices vertices;
    // Ordered, disjoint subsets of the existing triangles. Point ranges
    // share an anchor and leave the ordinary chart's vertex order intact.
    std::vector<ReliefRange> reliefRanges{};
    ChartLayer layer{ChartLayer::areas};
    SoundingUnit soundingUnit{SoundingUnit::any};
    std::vector<LayoutRange> layoutRanges{};
    std::vector<FeatureRange> featureRanges{};
    // Cached upper bound for fully annotated, optional tiles. Zero requires
    // per-range evaluation. Full mode always uses the individual ranges.
    float maxStandardMpp{};
    std::vector<VisibilityController> visibilityControllers{};

    void markFeature(std::uint32_t record, std::uint32_t first, float soundingDepth = 0) {
        const auto count = static_cast<std::uint32_t>(vertices.size()) - first;
        if (record == 0 || count == 0) return;
        if (!featureRanges.empty()) {
            auto& previous = featureRanges.back();
            if (previous.record == record && previous.firstVertex + previous.vertexCount == first &&
                (layer != ChartLayer::soundings ||
                 (previous.soundingDepth == soundingDepth &&
                  vertices[previous.firstVertex].x == vertices[first].x &&
                  vertices[previous.firstVertex].y == vertices[first].y))) {
                previous.vertexCount += count;
                return;
            }
        }
        featureRanges.push_back({record, first, count, soundingDepth});
    }

    std::uint32_t retainGeometryController(const VisibilityController& controller) {
        if (visibilityControllers.empty() || visibilityControllers.back() != controller) {
            visibilityControllers.push_back(controller);
        }
        return static_cast<std::uint32_t>(visibilityControllers.size());
    }

    [[nodiscard]] const VisibilityController* geometryController(const LayoutRange& range) const {
        return range.kind == LayoutKind::geometry && range.group > 0 && range.group <= visibilityControllers.size()
            ? &visibilityControllers[range.group - 1] : nullptr;
    }

    void markLayout(LayoutRange range, const VisibilityController* controller = nullptr) {
        if (controller) range.group = retainGeometryController(*controller);
        if (!layoutRanges.empty()) {
            auto& previous = layoutRanges.back();
            if (previous.group == range.group && previous.kind == range.kind && previous.movable == range.movable &&
                previous.rank == range.rank && previous.visibility == range.visibility &&
                previous.firstVertex + previous.vertexCount == range.firstVertex) {
                previous.vertexCount += range.vertexCount;
                return;
            }
        }
        layoutRanges.push_back(range);
    }

    void markRelief(ReliefKind kind, std::uint32_t first) {
        const auto count = static_cast<std::uint32_t>(vertices.size()) - first;
        if (count == 0) return;
        if (!reliefRanges.empty()) {
            auto& previous = reliefRanges.back();
            if (previous.kind == kind && previous.firstVertex + previous.vertexCount == first &&
                (kind == ReliefKind::area ||
                 (vertices[previous.firstVertex].x == vertices[first].x &&
                  vertices[previous.firstVertex].y == vertices[first].y))) {
                previous.vertexCount += count;
                return;
            }
        }
        reliefRanges.push_back({kind, first, count});
    }
};

inline float standardTileScaleUpperBound(const Tile& tile) {
    float bound = 0;
    std::size_t end = 0;
    for (const auto& range : tile.layoutRanges) {
        if (range.firstVertex != end) return 0;
        const auto limit = optionalVisibilityUpperBound(range.visibility);
        if (limit == 0) return 0;
        bound = std::max(bound, limit);
        end = std::size_t{range.firstVertex} + range.vertexCount;
    }
    return end == tile.vertices.size() ? bound : 0;
}

// The palette-dependent part of the portrayal: symbol pixels drawn in one
// palette's colors, with that palette's token colors and background.
struct SymbolAtlas {
    enum class PointDetail : std::uint8_t { none, shoreline, hazard, elevation };
    struct DetailSymbol {
        float u, v;
        PointDetail detail;
    };

    std::vector<std::uint8_t> rgba;
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t background{color(147, 174, 187)};
    // Display color of each palette token, by index. Empty leaves tokens unchanged.
    std::vector<std::uint32_t> palette{};
    // Digest of the symbol positions. Atlases with the same layout fit the same chart geometry.
    std::string layout{};
    // Texture origins for point symbols whose spacing depends on view scale.
    std::vector<DetailSymbol> detailSymbols{};
    // Semantic background fills, indexed by the immutable catalogue token.
    // Never infer a shoreline from the RGB of a display palette.
    enum class Surface : std::uint8_t { unknown, land, water, drying };
    std::array<Surface, paletteTokenCount> surfaces{};

    // S-101 PRTSUR01. Spacing is in logical pixels and the glyph is
    // sampled from this palette's symbol atlas.
    struct WaterPattern {
        std::array<float, 4> uv{};
        std::array<float, 2> glyphSize{};
        std::array<float, 2> repeat{};
        float rowShift{};
        std::uint32_t ink{};
    };
    WaterPattern waterPattern{};
    // The built-in symbols, for charts drawn without the IHO catalogue.
    bool basic{};
    // An atlas that is white throughout has only the opacity of each pixel, and no rgba.
    std::vector<std::uint8_t> opacity{};

    [[nodiscard]] bool hasPixels() const { return !rgba.empty() || !opacity.empty(); }
};

struct EncSource {
    std::filesystem::path path;
    // Selects a local ZIP member in sorted base-path order. NOAA ZIPs use the
    // cell name and loose cells open the base file directly.
    std::optional<std::size_t> archiveIndex;
    std::string fingerprint{};
    std::optional<unsigned> expectedUpdate{};

    bool operator==(const EncSource&) const = default;
};

struct PortrayalRejections {
    std::uint32_t date{};
    std::uint32_t category{};
};

// A prepared mesh page retains every tile intersecting this projected region.
// The complete cell bounds, source identity and feature index are unchanged.
struct ChartMeshPage {
    Bounds region;
    bool hasCoverageTiles{};
    // A first view built directly from a spatial query. The complete
    // generation will replace it after the whole cell has been indexed.
    // Smallest display scale denominator included, or zero for a full mesh.
    unsigned previewScale{};

    bool operator==(const ChartMeshPage&) const = default;
};

struct ChartPageRequest {
    Bounds required; // View and the renderer's chart-symbol margin.
    Bounds preferred; // Extra space to reuse the same page on small pans.
    double metresPerPixel{};
    std::optional<Bounds> rasterRequired{}; // Visible raster footprint, without vector symbol margins.

    bool operator==(const ChartPageRequest&) const = default;
};

class ResourceReservation;
class DatasetGeneration;
struct ChartRasterPage;

struct ChartGeometryCounts {
    std::size_t tiles{};
    std::size_t triangles{};
};

struct CellSafetyPortrayal {
    double depth{};
    double requestedContour{};
    std::optional<double> effectiveContour;

    bool operator==(const CellSafetyPortrayal&) const = default;
};

struct Chart {
    std::string name;
    Bounds bounds;
    std::uint32_t compilationScale{}; // Denominator, when present in the ENC.
    std::uint32_t usageBand{};
    std::vector<Tile> tiles;
    std::shared_ptr<const SymbolAtlas> atlas{};
    EncSource encSource{}; // Attached by the source loader after cache reads.
    PortrayalRejections rejected{};
    std::string inventoryId{};
    std::string issueDate{};
    std::string warning{}; // Limits of an S-101 dataset, in English.
    std::shared_ptr<ResourceReservation> managedMemory{};
    std::shared_ptr<const DatasetGeneration> generation{};
    std::optional<ChartMeshPage> meshPage{};
    std::optional<ChartGeometryCounts> geometryCounts{}; // Metadata-only cache reads.
    std::uint64_t portrayalRevision{};
    std::string sourcePackageVersion{};
    std::optional<CellSafetyPortrayal> safetyPortrayal{};
    std::shared_ptr<const ChartRasterPage> rasterPage{};

    [[nodiscard]] const std::string& id() const { return inventoryId.empty() ? name : inventoryId; }
};

enum class ReliefPresentation { automatic, standard, shaded, nautical3d, exploration };

struct ReliefStyle {
    double tiltThreshold{60.0};
    float landExaggeration{2.0F};
    float depthExaggeration{12.0F};
    ReliefPresentation mode{ReliefPresentation::automatic};
    float shadeStrength{1.0F};
    float lightAzimuth{315.0F};
    float lightElevation{20.0F};
    float opacity{1.0F};
    float lodErrorPixels{6.0F};
    bool showLand{true};
    bool showWater{true};
    bool showLabels{true};
    bool showAids{true}; // Buoys, their mooring chains and lighthouses.

    bool operator==(const ReliefStyle&) const = default;
};

struct View {
    Point center;
    double metersPerPixel{1.0}; // Per logical window pixel.
    double rotation{}; // Clockwise chart rotation, in degrees.
    double tilt{}; // Tilt from overhead, in degrees.
    bool retainRelief{}; // Carry the previous mode through the tilt hysteresis band.
    ReliefStyle relief{};

    bool operator==(const View&) const = default;
};

} // namespace chart
