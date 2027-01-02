/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "geographic.hpp"
#include "view.hpp"
#include "common.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace chart_api::chart {

using OverlayId = std::uint64_t;

enum class OverlayGlyph { arrow, diamond, cross };
enum class OverlayCollision { ignore, avoid, reserve };
enum class OverlayDepth { seaLevel, terrain, elevation };

struct OverlayStyle {
    std::uint32_t stroke{0xffe16e1eU};
    std::uint32_t fill{};
    double lineWidthPixels{2};
    double sizePixels{14};
    double opacity{1};

    bool operator==(const OverlayStyle&) const = default;
};

struct OverlayPolicy {
    bool visible{true};
    bool pickable{true};
    int zOrder{};
    int priority{};
    // Avoid yields to reserved screen space. Reserve claims space for chart labels.
    OverlayCollision collision{OverlayCollision::ignore};
    // Safety-critical objects bypass collision culling and claim the space that
    // they cover. Lines and unfilled shapes cover none, so the chart symbols
    // within a range ring or beside a course line stay visible.
    bool safetyCritical{};
    // Geographic geometry uses one policy throughout the object. Overlays paint
    // above chart/relief surfaces, with terrain placement at the mesh elevation.
    OverlayDepth depth{OverlayDepth::seaLevel};
    double elevationMetres{};

    bool operator==(const OverlayPolicy&) const = default;
};

struct OverlayPoint {
    GeoPoint position;
    bool operator==(const OverlayPoint&) const = default;
};
struct OverlaySymbol {
    GeoPoint position;
    double bearingDegrees{};
    OverlayGlyph glyph{OverlayGlyph::arrow};
    bool operator==(const OverlaySymbol&) const = default;
};
struct OverlayPolyline {
    std::vector<GeoPoint> points;
    bool operator==(const OverlayPolyline&) const = default;
};
// Rings contain one exterior followed by its holes. Closing vertices are optional.
struct OverlayPolygon {
    std::vector<std::vector<GeoPoint>> rings;
    bool operator==(const OverlayPolygon&) const = default;
};
struct OverlayCircle {
    GeoPoint center;
    double radiusMetres{};
    double startBearingDegrees{};
    double sweepDegrees{360};
    bool operator==(const OverlayCircle&) const = default;
};
struct OverlayText {
    GeoPoint position;
    std::string text;
    Point offsetPixels{};
    bool operator==(const OverlayText&) const = default;
};
struct OverlayAnnotation {
    // Position and offsets use SDL logical pixels, measured from the upper left.
    Point position;
    std::string text;
    bool leftAligned{};
    // Zero uses the normal screen-label width; a positive logical width bounds the text.
    double maxWidthPixels{};
    // OpenBridge annotations use text as a built-in icon name and sizePixels as the side length.
    enum class Style { plain, embossed, openBridge, bold };
    Style style{Style::plain};
    bool operator==(const OverlayAnnotation&) const = default;
};
struct OverlayScreenPath {
    // SDL logical pixels. Closed paths are simple polygons; open paths are strokes.
    std::vector<Point> points;
    bool closed{};
    // Rounds a closed, axis-aligned rectangle. Its border stays inside the
    // rectangle and its edges are antialiased without relying on multisampling.
    double cornerRadius{};
    // Paints only the top right corner of that rectangle, cut diagonally this
    // far along both sides. It follows the same rounding and antialiasing.
    double cornerMark{};
    bool operator==(const OverlayScreenPath&) const = default;
};
struct OverlayImage {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> rgba; // Straight-alpha RGBA8, top row first.
};
struct OverlayRaster {
    // Keep pixels immutable while referenced. Replacing this pointer updates the texture.
    std::shared_ptr<const OverlayImage> image;
    std::array<GeoPoint, 4> corners; // NW, NE, SW, SE texel corners, in that order.
    bool operator==(const OverlayRaster&) const = default;
};
struct OverlayPaths {
    // Original geographic vertices prepared outside the render thread. A
    // one-vertex path is a point and longer paths are stroked in source order.
    std::vector<std::vector<GeoPoint>> paths;
    bool operator==(const OverlayPaths&) const = default;
};

struct OverlayHighlight {
    // WGS 84 WKB, for example the geometry returned by FeatureStore::feature().
    std::vector<std::uint8_t> geographicWkb;
    bool operator==(const OverlayHighlight&) const = default;
};

using OverlayGeometry = std::variant<OverlayPoint, OverlaySymbol, OverlayPolyline, OverlayPolygon,
                                     OverlayCircle, OverlayText, OverlayAnnotation, OverlayRaster,
                                     OverlayHighlight, OverlayScreenPath, OverlayPaths>;

struct DynamicOverlay {
    OverlayId id{};
    OverlayGeometry geometry;
    OverlayStyle style;
    OverlayPolicy policy;
    std::string applicationId{};
    std::optional<std::chrono::steady_clock::time_point> expires{};
    double minimumScale{}, maximumScale{};
    bool screenBearing{};
};

struct OverlayBatch {
    std::vector<DynamicOverlay> upsert;
    std::vector<OverlayId> remove;
};

struct OverlayBatchResult {
    std::vector<OverlayId> rejected;
};

struct OverlayHit {
    OverlayId id{};
    double distancePixels{};
};

} // namespace chart_api::chart
