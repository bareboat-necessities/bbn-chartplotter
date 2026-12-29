/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/graticule_scene.hpp"
#include "core/graticule.hpp"

#include <cairo.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <ranges>
#include <stdexcept>

namespace chart {
namespace {

constexpr double fontSize = 11;
constexpr double haloWidth = 1.75;
constexpr double labelGap = 3;
constexpr std::array<std::pair<char32_t, const char*>, 17> characters{{
    {U'0', "0"}, {U'1', "1"}, {U'2', "2"}, {U'3', "3"}, {U'4', "4"}, {U'5', "5"}, {U'6', "6"}, {U'7', "7"},
    {U'8', "8"}, {U'9', "9"}, {U'.', "."}, {U'°', "°"}, {U'′', "′"}, {U'N', "N"}, {U'S', "S"}, {U'E', "E"},
    {U'W', "W"},
}};

struct Colors {
    std::uint32_t line, ink, paper;
};

// Greys that recede behind chart information, after the S-101 CHGRD token.
Colors colors(ChartPalette palette) {
    switch (palette) {
    case ChartPalette::dusk: return {color(107, 127, 137, 120), color(132, 152, 162), color(20, 27, 31)};
    case ChartPalette::night: return {color(58, 72, 80, 130), color(74, 92, 101), color(5, 8, 10)};
    case ChartPalette::day: break;
    }
    return {color(52, 70, 82, 105), color(30, 42, 50), color(252, 253, 253)};
}

// Graticule labels hold only the characters above, so every sequence is valid.
std::u32string decode(std::string_view text) {
    std::u32string result;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        const int more = lead < 0x80 ? 0 : lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        char32_t value = more ? lead & (0x3fU >> more) : lead;
        for (int k = 0; k < more && i < text.size(); ++k) value = value << 6U | (static_cast<unsigned char>(text[i++]) & 0x3fU);
        result += value;
    }
    return result;
}

bool overlaps(const Bounds& a, const Bounds& b) {
    return a.west < b.east && a.east > b.west && a.south < b.north && a.north > b.south;
}

} // namespace

GraticuleGlyphs rasterizeGraticuleGlyphs(double fontPixels, double haloPixels) {
    using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
    using Context = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;
    const auto check = [](cairo_status_t status) {
        if (status != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error(std::string("Rasterize coordinate labels: ") + cairo_status_to_string(status));
    };
    const auto prepare = [&](cairo_t* context) {
        cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(context, fontPixels);
        cairo_set_line_join(context, CAIRO_LINE_JOIN_ROUND);
        cairo_set_line_width(context, 2 * haloPixels);
        cairo_set_source_rgba(context, 1, 1, 1, 1);
    };
    GraticuleGlyphs result;
    // A clear pixel around each halo stops bilinear samples from its neighbor.
    result.padding = static_cast<int>(std::ceil(haloPixels)) + 1;
    int width{};
    double ascent{};
    {
        const Surface measure(cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1), cairo_surface_destroy);
        const Context context(cairo_create(measure.get()), cairo_destroy);
        prepare(context.get());
        // All labels are digits, capitals and raised marks, without descenders.
        double bottom{};
        for (const auto& [character, utf8] : characters) {
            cairo_text_extents_t extents;
            cairo_text_extents(context.get(), utf8, &extents);
            ascent = std::max(ascent, std::ceil(-extents.y_bearing));
            bottom = std::max(bottom, std::ceil(extents.y_bearing + extents.height));
            const auto advance = std::max(1, static_cast<int>(std::lround(extents.x_advance)));
            const auto ink = static_cast<int>(std::ceil(std::max(extents.x_advance, extents.x_bearing + extents.width)));
            const auto cell = std::max(advance, ink) + 2 * result.padding;
            result.glyphs.emplace(character, GraticuleGlyphs::Glyph{width, cell, advance});
            width += cell;
        }
        check(cairo_status(context.get()));
        result.height = static_cast<int>(ascent + bottom) + 2 * result.padding;
    }
    const Surface surface(cairo_image_surface_create(CAIRO_FORMAT_A8, width, 2 * result.height), cairo_surface_destroy);
    check(cairo_surface_status(surface.get()));
    const Context context(cairo_create(surface.get()), cairo_destroy);
    prepare(context.get());
    for (const auto& [character, utf8] : characters) {
        const auto x = result.glyphs.at(character).left + result.padding;
        const auto y = result.padding + ascent;
        cairo_move_to(context.get(), x, y);
        cairo_text_path(context.get(), utf8);
        cairo_stroke_preserve(context.get());
        cairo_fill(context.get());
        cairo_move_to(context.get(), x, y + result.height);
        cairo_show_text(context.get(), utf8);
    }
    check(cairo_status(context.get()));
    cairo_surface_flush(surface.get());
    auto image = std::make_shared<OverlayImage>();
    image->width = static_cast<std::uint32_t>(width);
    image->height = static_cast<std::uint32_t>(2 * result.height);
    image->rgba.resize(std::size_t{image->width} * image->height * 4, 255);
    const auto* alpha = cairo_image_surface_get_data(surface.get());
    const auto stride = cairo_image_surface_get_stride(surface.get());
    for (std::uint32_t y = 0; y < image->height; ++y) {
        for (std::uint32_t x = 0; x < image->width; ++x) {
            image->rgba[(std::size_t{y} * image->width + x) * 4 + 3] = alpha[std::size_t{y} * stride + x];
        }
    }
    result.image = std::move(image);
    return result;
}

struct GraticuleScene::Paint {
    std::vector<Vertex>& vertices;
    const GraticuleGlyphs& glyphs;
    Point scale; // Physical pixels per logical pixel.

    [[nodiscard]] double snapX(double x) const { return std::round(x * scale.x); }
    [[nodiscard]] double snapY(double y) const { return std::round(y * scale.y); }

    void vertex(double x, double y, std::uint32_t ink, float u = -1, float v = 0) {
        vertices.push_back({static_cast<float>(x), static_cast<float>(y), 0, 0, ink, u, v});
    }

    // Physical pixels in, so that straight edges stay sharp.
    void quad(const Bounds& box, std::uint32_t ink, const Bounds& uv = {-1, 0, -1, 0}) {
        const auto west = box.west / scale.x, east = box.east / scale.x;
        const auto top = box.south / scale.y, bottom = box.north / scale.y;
        const auto u0 = static_cast<float>(uv.west), u1 = static_cast<float>(uv.east);
        const auto v0 = static_cast<float>(uv.south), v1 = static_cast<float>(uv.north);
        vertex(west, top, ink, u0, v0);
        vertex(east, top, ink, u1, v0);
        vertex(west, bottom, ink, u0, v1);
        vertex(west, bottom, ink, u0, v1);
        vertex(east, top, ink, u1, v0);
        vertex(east, bottom, ink, u1, v1);
    }

    void box(double x0, double y0, double x1, double y1, std::uint32_t ink) {
        const Bounds area{snapX(std::min(x0, x1)), snapY(std::min(y0, y1)), snapX(std::max(x0, x1)), snapY(std::max(y0, y1))};
        if (area.west < area.east && area.south < area.north) quad(area, ink);
    }

    // One logical pixel wide, and at least one physical pixel.
    void line(Point a, Point b, std::uint32_t ink) {
        const auto thick = std::max(1., std::round(std::min(scale.x, scale.y)));
        const auto first = [&](double at) { return std::floor(at - (thick - 1) / 2); };
        if (std::abs(a.x - b.x) * scale.x < 0.01) {
            const auto x = first(a.x * scale.x);
            quad({x, snapY(std::min(a.y, b.y)), x + thick, snapY(std::max(a.y, b.y))}, ink);
        } else if (std::abs(a.y - b.y) * scale.y < 0.01) {
            const auto y = first(a.y * scale.y);
            quad({snapX(std::min(a.x, b.x)), y, snapX(std::max(a.x, b.x)), y + thick}, ink);
        } else {
            // The shader smooths a slanted line. See OverlayPaint::pen.
            const auto length = std::hypot(b.x - a.x, b.y - a.y);
            const Point normal{(a.y - b.y) / length, (b.x - a.x) / length};
            const auto corner = [&](Point at, double side) {
                vertex(at.x + normal.x * side, at.y + normal.y * side, ink, -1, 1);
                vertices.back().offsetX = static_cast<float>(side);
                vertices.back().offsetY = 0.5F;
            };
            corner(a, 1); corner(a, -1); corner(b, 1);
            corner(b, 1); corner(a, -1); corner(b, -1);
        }
    }

    [[nodiscard]] Point measure(std::u32string_view text) const {
        double width{};
        for (const auto character : text) width += glyphs.glyphs.at(character).advance;
        return {width / scale.x, (glyphs.height - 2 * glyphs.padding) / scale.y};
    }

    void text(std::u32string_view value, Point corner, std::uint32_t ink, bool halo) {
        const auto& image = *glyphs.image;
        auto x = snapX(corner.x) - glyphs.padding;
        const auto y = snapY(corner.y) - glyphs.padding;
        const double row = halo ? 0 : glyphs.height;
        for (const auto character : value) {
            const auto& glyph = glyphs.glyphs.at(character);
            quad({x, y, x + glyph.width, y + glyphs.height}, ink,
                 {static_cast<double>(glyph.left) / image.width, row / image.height,
                  static_cast<double>(glyph.left + glyph.width) / image.width, (row + glyphs.height) / image.height});
            x += glyph.advance;
        }
    }
};

void GraticuleScene::setStyle(std::optional<GraticuleStyle> style) {
    if (style_ == style) return;
    style_ = style;
    view_.reset();
}

bool GraticuleScene::project(View view, Point logical, Point drawable, std::span<const Bounds> obstacles) {
    if (view_ == view && logical_ == logical && drawable_ == drawable &&
        std::ranges::equal(obstacles_, obstacles, [](const auto& a, const auto& b) {
            return a.west == b.west && a.south == b.south && a.east == b.east && a.north == b.north;
        })) return false;
    const bool empty = vertices_.empty();
    vertices_.clear();
    view_ = view;
    logical_ = logical;
    drawable_ = drawable;
    obstacles_.assign(obstacles.begin(), obstacles.end());
    const Bounds window{0, 0, logical.x, logical.y - (style_ ? style_->bottomInset : 0)};
    const double band = style_ && style_->framed ? graticuleBand : 0;
    const Bounds frame{window.west + band, window.south + band, window.east - band, window.north - band};
    // A tiny window has no room for a chart between the scales.
    if (!style_ || drawable.x <= 0 || drawable.y <= 0 || frame.east - frame.west < 100 || frame.north - frame.south < 60) {
        if (empty) return false;
        ++generation_;
        return true;
    }

    const Point scale{drawable.x / logical.x, drawable.y / logical.y};
    if (const auto density = std::min(scale.x, scale.y); !glyphs_.image || density_ != density) {
        glyphs_ = rasterizeGraticuleGlyphs(fontSize * density, haloWidth * density);
        density_ = density;
    }
    const auto layout = layoutGraticule(ChartCoordinates(view, logical, drawable), frame);
    const auto [thin, ink, paper] = colors(style_->palette);
    Paint paint{vertices_, glyphs_, scale};
    for (const auto& [a, b] : layout.lines) paint.line(a, b, thin);

    // Labels stand beside their line, inside the frame. The first of two that
    // would overlap stays.
    struct Placed {
        std::u32string text;
        Bounds box;
    };
    std::vector<Placed> labels;
    for (std::size_t side = 0; side < layout.sides.size(); ++side) {
        for (const auto& division : layout.sides[side].divisions) {
            if (division.label.empty()) continue;
            auto text = decode(division.label);
            const auto size = paint.measure(text);
            Point corner;
            switch (side) {
            case Graticule::top: corner = {division.at + labelGap, frame.south + labelGap}; break;
            case Graticule::bottom: corner = {division.at + labelGap, frame.north - labelGap - size.y}; break;
            case Graticule::left: corner = {frame.west + labelGap, division.at - labelGap - size.y}; break;
            default: corner = {frame.east - labelGap - size.x, division.at - labelGap - size.y}; break;
            }
            const Bounds box{corner.x, corner.y, corner.x + size.x, corner.y + size.y};
            const Bounds room{box.west - 4, box.south - 2, box.east + 4, box.north + 2};
            if (!frame.contains(box) ||
                std::ranges::any_of(labels, [&](const auto& other) { return overlaps(room, other.box); }) ||
                std::ranges::any_of(obstacles, [&](const auto& other) { return overlaps(room, other); })) continue;
            labels.push_back({std::move(text), box});
        }
    }
    for (const auto& label : labels) paint.text(label.text, {label.box.west, label.box.south}, paper, true);
    for (const auto& label : labels) paint.text(label.text, {label.box.west, label.box.south}, ink, false);

    ++generation_;
    if (!style_->framed) return true;

    // The band outside the frame: a neat line, alternating bars and ticks.
    paint.box(window.west, window.south, window.east, frame.south, paper);
    paint.box(window.west, frame.north, window.east, window.north, paper);
    paint.box(window.west, frame.south, frame.west, frame.north, paper);
    paint.box(frame.east, frame.south, window.east, frame.north, paper);
    // Positions along a side and depths outward from the frame.
    const auto mark = [&](std::size_t side, double from, double to, double inner, double outer) {
        switch (side) {
        case Graticule::top: paint.box(from, frame.south - outer, to, frame.south - inner, ink); break;
        case Graticule::bottom: paint.box(from, frame.north + inner, to, frame.north + outer, ink); break;
        case Graticule::left: paint.box(frame.west - outer, from, frame.west - inner, to, ink); break;
        default: paint.box(frame.east + inner, from, frame.east + outer, to, ink); break;
        }
    };
    constexpr double strip = 4, outline = strip + 1;
    for (std::size_t side = 0; side < layout.sides.size(); ++side) {
        const bool level = side == Graticule::top || side == Graticule::bottom;
        const auto from = level ? frame.west : frame.south, to = level ? frame.east : frame.north;
        mark(side, from - 1, to + 1, 0, 1);
        mark(side, from - outline, to + outline, strip, outline);
        for (const auto& [start, end] : layout.sides[side].bars) mark(side, start, end, 1, strip);
        for (const auto& division : layout.sides[side].divisions) {
            const auto start = std::clamp(division.at - 0.5, from, to - 1);
            const auto reach = division.rank == GraticuleRank::line ? graticuleBand
                : division.rank == GraticuleRank::bar ? outline + 3 : outline + 2;
            mark(side, start, start + 1, division.rank == GraticuleRank::line ? 0 : outline, reach);
        }
    }
    return true;
}

} // namespace chart
