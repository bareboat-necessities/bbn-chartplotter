/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/enc_text.hpp"
#include "render/overlays.hpp"

#include <functional>
#include <map>
#include <span>

namespace chart {

struct OverlayDraw {
    OverlayId id{};
    Bounds bounds;
    std::uint32_t firstVertex{};
    std::uint32_t vertexCount{};
    bool pickable{};
    std::shared_ptr<const OverlayImage> image;
};

// CPU scene in SDL logical pixels. A rendered snapshot supplies matching picks.
class OverlayScene {
public:
    using ElevationSampler = std::function<double(Point)>;

    void apply(OverlayBatch batch);
    void project(const ChartCoordinates& coordinates, View view, Point size,
                 std::span<const Bounds> occupied, const ElevationSampler& sampleElevation = {});
    [[nodiscard]] bool containsImage(const OverlayImage* image) const;
    [[nodiscard]] std::vector<OverlayHit> pick(Point logical, double tolerance) const;
    [[nodiscard]] std::span<const Vertex> vertices() const { return vertices_; }
    [[nodiscard]] std::span<const OverlayDraw> draws() const { return draws_; }
    [[nodiscard]] std::span<const Bounds> reservations() const { return reserved_; }

private:
    using Shape = std::variant<OverlayPoint, OverlayPolyline, OverlayPolygon>;
    struct Entry {
        DynamicOverlay overlay;
        std::vector<Shape> geometry;
        std::vector<TextRun> text;
    };

    [[nodiscard]] static Entry prepare(DynamicOverlay overlay);

    std::map<OverlayId, Entry> entries_;
    std::vector<const Entry*> candidates_;
    std::vector<Vertex> vertices_;
    std::vector<Vertex> sortedVertices_;
    std::vector<OverlayDraw> draws_;
    std::vector<Bounds> reserved_;
};

} // namespace chart
