/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart_layers.hpp"

#include "core/chart.hpp"
#include "core/scale_visibility.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace chart {

struct ChartVertex {
    float x;
    float y;
    std::uint32_t color;
    ChartLayer layer{ChartLayer::areas};
    float max_scale{}; // SCAMIN denominator, shared by the vertices of a primitive.
    std::uint32_t source_record{};
};

// Both the source feature and a portrayal rule may limit a drawing instruction.
// A zero denominator means the respective limit is absent.
constexpr float stricter_scale_limit(float feature, float rule) {
    if (rule <= 0) return feature;
    if (feature <= 0) return rule;
    return feature < rule ? feature : rule;
}

constexpr std::uint32_t rgba(std::uint32_t red, std::uint32_t green, std::uint32_t blue,
                             std::uint32_t alpha = 255) {
    return red | (green << 8U) | (blue << 16U) | (alpha << 24U);
}

struct ChartBounds {
    float min_x{};
    float min_y{};
    float max_x{};
    float max_y{};
};

struct EncOrigin {
    double longitude{};
    double latitude{};
    bool operator==(const EncOrigin&) const = default;
};

// Three vertices in normalized sprite coordinates. A zero triangle denotes a full sprite.
using SymbolClipTriangle = std::array<std::uint16_t, 6>;
inline constexpr double symbol_clip_extent = 65'535.0;

struct EncMotif {
    std::string glyph;
    float metres_per_mm;
    float rotation_degrees;
    std::optional<ChartBounds> clip;
    SymbolClipTriangle clip_triangle{};
    float max_scale{};
};

struct EncPoint {
    float x;
    float y;
    std::string acronym;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::optional<EncMotif> motif{};
    float world_units_per_pixel{};
    double safety_contour{-1};
    std::string s101_type{};
    bool native_s101{};
    std::uint32_t source_record{};
    // Ordered replay of a streamed cell resolves associations before portrayal.
    std::uint64_t sourceOrder{};
    std::optional<int> resolvedTopmark{};
    std::uint32_t resolvedTopmarkRecord{};
    bool attachedTopmark{};
    std::uint32_t resolvedTopmarkScale{};
};

struct Sounding {
    float x;
    float y;
    float depth;
    float max_scale{};     // SCAMIN denominator; zero when unbounded.
    float world_units_per_pixel{};
    std::uint32_t vertical_quality{};
    std::uint32_t vertical_technique{};
    std::uint32_t status{};
    std::uint8_t horizontal_quality{}; // QUAPOS; zero when unknown.
    std::uint32_t source_record{};
    std::uint64_t sourceOrder{};
    bool native_s101{};
    bool shoalerThanDepthArea{};
    std::uint32_t sourceScale{};
};

struct FeatureInfo {
    ChartBounds bounds;
    float max_scale{};
    // zero for points, one for curves, two for surfaces.
    std::uint8_t dimension{};
    std::string acronym;
    std::string name;
    std::string source_cell;
    std::string attributes;
    std::vector<std::uint8_t> geometry;
};

struct PointTriangleRun {
    std::size_t first, count;
    VisibilityMetadata visibility;
    VisibilityController controller{};
    // Set for figures the catalogue sizes in display millimetres, such as light
    // rings, sector arcs and short sector legs. Their triangles surround this
    // point at default_metres_per_mm. Other runs have true map positions.
    std::optional<Point> displayAnchor{};
};

struct EncScene {
    ChartBounds bounds;
    EncOrigin origin;
    std::vector<ChartVertex> triangles;
    std::vector<ChartVertex> lines;
    std::vector<EncPoint> points;
    std::vector<Sounding> soundings;
    std::vector<FeatureInfo> features;
    float compilation_scale{14'000.0F};
    PortrayalRejections rejected{};
    bool inland{};
    std::uint8_t usage_band{};
    // Absolute triangle ordinals. Unclassified primitives need no entry.
    std::vector<PointTriangleRun> pointRuns;
};

struct SymbolInstance {
    float x;
    float y;
    float width;
    float height;
    float anchor_x;
    float anchor_y;
    float u0;
    float v0;
    float u1;
    float v1;
    float rotation{};      // Clockwise from upright in screen coordinates, in radians.
    float max_scale{};     // SCAMIN denominator; zero when unbounded.
    // Positive scales in chart units, zero fixes pixel size, negative shrinks only when zoomed out.
    float world_units_per_pixel{};
    SymbolClipTriangle clip_triangle{};
    ChartLayer layer{ChartLayer::symbols};
    SoundingUnit soundingUnit{SoundingUnit::any};
    std::uint32_t layout_group{};
    float layout_rank{};
    LayoutKind layout_kind{};
    bool layout_movable{};
    std::uint32_t source_record{};
    float sounding_depth{}; // Original observation, before display-unit conversion.
    std::uint64_t sourceOrder{};
    std::uint8_t portrayalPriority{};
    VisibilityMetadata visibility{};
};

struct AtlasImage {
    std::vector<std::uint8_t> rgba;
    std::uint32_t width{};
    std::uint32_t height{};
};

struct RenderScene {
    ChartBounds bounds;
    EncOrigin origin;
    std::vector<ChartVertex> triangles;
    std::vector<ChartVertex> lines;
    std::vector<SymbolInstance> symbols;
    std::vector<FeatureInfo> features;
    AtlasImage atlas;
    std::uint32_t background{rgba(147, 174, 187)};
};

} // namespace chart
