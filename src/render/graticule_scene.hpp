/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once
#include "facade/include/chart_api/chart/presentation.hpp"

#include "core/tile_vertices.hpp"
#include "portrayal/palette.hpp"
#include "render/overlays.hpp"

#include <map>
#include <optional>
#include <span>
#include <string_view>

namespace chart {

struct GraticuleStyle {
    ChartPalette palette{ChartPalette::day};
    // Logical pixels below the frame, such as the status bar.
    double bottomInset{};
    // Without the frame, lines and labels reach the edge of the window.
    bool framed{true};

    bool operator==(const GraticuleStyle&) const = default;
};

// Width of the scale frame on every side, in logical pixels.
using chart_api::chart::graticuleBand;

// The digits and signs of coordinate labels at one display density. Every
// label shares this image, so moving the chart never rasterizes text.
struct GraticuleGlyphs {
    struct Glyph {
        int left{};
        int width{};
        int advance{};
    };
    std::shared_ptr<const OverlayImage> image; // Halos in the top half, ink below.
    std::map<char32_t, Glyph> glyphs;
    int height{};
    int padding{};
};
[[nodiscard]] GraticuleGlyphs rasterizeGraticuleGlyphs(double fontPixels, double haloPixels);

// Coordinate lines, labels and the scale frame as one screen-space mesh in SDL
// logical pixels. It holds no Vulkan objects.
class GraticuleScene {
public:
    void setStyle(std::optional<GraticuleStyle> style);
    [[nodiscard]] bool visible() const { return style_.has_value(); }
    [[nodiscard]] bool framed() const { return style_ && style_->framed; }
    // Labels keep clear of the obstacles. Returns true when the mesh changed.
    bool project(View view, Point logical, Point drawable, std::span<const Bounds> obstacles);
    [[nodiscard]] std::span<const Vertex> vertices() const { return vertices_; }
    [[nodiscard]] const GraticuleGlyphs& glyphs() const { return glyphs_; }
    [[nodiscard]] std::uint64_t generation() const { return generation_; }

private:
    struct Paint;

    std::optional<GraticuleStyle> style_;
    std::optional<View> view_;
    Point logical_, drawable_;
    std::vector<Bounds> obstacles_;
    std::vector<Vertex> vertices_;
    GraticuleGlyphs glyphs_;
    double density_{};
    std::uint64_t generation_{};
};

} // namespace chart
