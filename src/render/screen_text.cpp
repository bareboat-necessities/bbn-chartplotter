/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_overlay.hpp"

#include "openbridge.hpp"
#include <pango/pangocairo.h>
#include <librsvg/rsvg.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace chart {
namespace {

constexpr int maximumDimension = 4096;
constexpr std::size_t maximumTextBytes = 16 * 1024;
constexpr std::size_t maximumLines = 64;

using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
using Context = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;
using FontOptions = std::unique_ptr<cairo_font_options_t, decltype(&cairo_font_options_destroy)>;

ResourceReservation reserve(ResourceManager* resources, ResourceKind kind, std::size_t bytes,
                            Priority priority) {
    if (!resources) return {};
    auto charge = resources->tryReserve(kind, bytes, priority);
    if (!charge) throw ResourcePressure("Screen text exceeds its managed memory budget");
    return std::move(*charge);
}

void check(cairo_status_t status) {
    if (status != CAIRO_STATUS_SUCCESS) {
        throw ResourcePressure("Screen text rasterization could not be completed");
    }
}

ScreenOverlayRaster iconRaster(std::string_view name, Point anchor, double size, Point scale,
                               ResourceManager* resources, Priority priority) {
    ScreenOverlayRaster result;
    const auto icon = std::ranges::find(openBridgeIcons, name, &OpenBridgeIcon::name);
    if (icon == std::end(openBridgeIcons)) return result;
    const int w = std::max(1, static_cast<int>(std::round(size * scale.x)));
    const int h = std::max(1, static_cast<int>(std::round(size * scale.y)));
    const auto bytes = static_cast<std::size_t>(w) * h * 4;
    auto working = reserve(resources, ResourceKind::preparation, 64 * 1024 + bytes, priority);
    result.charge = reserve(resources, ResourceKind::overlayRaster, sizeof(OverlayImage) + bytes, priority);
    std::unique_ptr<RsvgHandle, decltype(&g_object_unref)> handle(
        rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(icon->svg.data()), icon->svg.size(), nullptr),
        g_object_unref);
    if (!handle) throw std::runtime_error("Invalid embedded OpenBridge SVG");
    Surface surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h), cairo_surface_destroy);
    check(cairo_surface_status(surface.get()));
    Context context(cairo_create(surface.get()), cairo_destroy);
    const RsvgRectangle viewport{0, 0, static_cast<double>(w), static_cast<double>(h)};
    if (!rsvg_handle_render_document(handle.get(), context.get(), &viewport, nullptr))
        throw std::runtime_error("Cannot render OpenBridge icon");
    check(cairo_status(context.get()));
    cairo_surface_flush(surface.get());
    auto image = std::make_shared<OverlayImage>();
    image->width = w;
    image->height = h;
    image->rgba.resize(bytes, 255);
    const auto* data = cairo_image_surface_get_data(surface.get());
    const auto stride = cairo_image_surface_get_stride(surface.get());
    for (int y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(data + y * stride);
        for (int x = 0; x < w; ++x)
            image->rgba[(static_cast<std::size_t>(y) * w + x) * 4 + 3] = static_cast<std::uint8_t>(row[x] >> 24);
    }
    const double left = std::round(anchor.x - w * .5), top = std::round(anchor.y - h * .5);
    result.bounds = {left / scale.x, top / scale.y, (left + w) / scale.x, (top + h) / scale.y};
    result.image = std::move(image);
    return result;
}

struct Line {
    PangoLayoutLine* glyphs; // Borrowed from the layout until the final draw.
    Bounds ink;
    Point origin{};
};

} // namespace

unsigned screenCharacterColumns(std::string_view character) {
    if (character.empty()) return 0;
    if (static_cast<unsigned char>(character.front()) < 0x80) return 1;
    const auto value = g_utf8_get_char_validated(character.data(), character.size());
    if (!g_unichar_validate(value)) return 1;
    if (g_unichar_iszerowidth(value)) return 0;
    return g_unichar_iswide(value) ? 2 : 1;
}

ScreenOverlayRaster rasterizeScreenText(const OverlayAnnotation& annotation, double fontSizePixels,
                                        Point pixelsPerLogical, ResourceManager* resources,
                                        Priority priority) {
    ScreenOverlayRaster result;
    if (annotation.text.empty()) return result;
    const auto positive = [](double value) { return std::isfinite(value) && value > 0; };
    if (!positive(fontSizePixels) || !positive(pixelsPerLogical.x) || !positive(pixelsPerLogical.y) ||
        !std::isfinite(annotation.position.x) || !std::isfinite(annotation.position.y) ||
        !std::isfinite(annotation.maxWidthPixels) || annotation.maxWidthPixels < 0) {
        throw std::invalid_argument("Invalid screen text size or position");
    }
    if (annotation.text.size() > maximumTextBytes) {
        throw ResourcePressure("Screen text exceeds the bounded rasterization work limit");
    }
    const auto lineCount = std::size_t{1} + std::ranges::count(annotation.text, '\n');
    if (lineCount > maximumLines ||
        fontSizePixels * pixelsPerLogical.x > maximumDimension ||
        fontSizePixels * pixelsPerLogical.y > maximumDimension) {
        throw ResourcePressure("Screen text exceeds the bounded rasterization work limit");
    }
    const Point anchor{annotation.position.x * pixelsPerLogical.x,
                       annotation.position.y * pixelsPerLogical.y};
    if (!std::isfinite(anchor.x) || !std::isfinite(anchor.y)) {
        throw std::invalid_argument("Screen text position exceeds framebuffer coordinates");
    }

    if (annotation.style == OverlayAnnotation::Style::openBridge)
        return iconRaster(annotation.text, anchor, fontSizePixels, pixelsPerLogical, resources, priority);
    const bool embossed = annotation.style == OverlayAnnotation::Style::embossed;

    // Admit the bounded font/context and glyph working set before asking Cairo
    // to allocate it. The actual A8 surface is admitted separately below.
    auto workingCharge = reserve(resources, ResourceKind::preparation,
        64 * 1024 + annotation.text.size() * 64 + lineCount * sizeof(Line), priority);
    Surface measure(cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1), cairo_surface_destroy);
    check(cairo_surface_status(measure.get()));
    Context context(cairo_create(measure.get()), cairo_destroy);
    check(cairo_status(context.get()));
    FontOptions fontOptions(cairo_font_options_create(), cairo_font_options_destroy);
    check(cairo_font_options_status(fontOptions.get()));
    cairo_font_options_set_antialias(fontOptions.get(), CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(fontOptions.get(), CAIRO_HINT_STYLE_FULL);
    cairo_font_options_set_hint_metrics(fontOptions.get(), CAIRO_HINT_METRICS_ON);
    cairo_set_font_options(context.get(), fontOptions.get());
    // Shape the complete UTF-8 string once. Pango selects a matching font
    // for each run using the system language and available glyph coverage.
    // Measure and paint the same glyphs in native framebuffer pixels.
    using Layout = std::unique_ptr<PangoLayout, decltype(&g_object_unref)>;
    using Description = std::unique_ptr<PangoFontDescription, decltype(&pango_font_description_free)>;
    Layout layout(pango_cairo_create_layout(context.get()), g_object_unref);
    Description font(pango_font_description_new(), pango_font_description_free);
    const double size = fontSizePixels * pixelsPerLogical.y;
    pango_font_description_set_family(font.get(), "DejaVu Sans");
    pango_font_description_set_absolute_size(font.get(), size * PANGO_SCALE);
    if (embossed) pango_font_description_set_weight(font.get(), PANGO_WEIGHT_BOLD);
    pango_layout_set_font_description(layout.get(), font.get());
    std::unique_ptr<gchar, decltype(&g_free)> utf8(
        g_utf8_make_valid(annotation.text.data(), annotation.text.size()), g_free);
    pango_layout_set_text(layout.get(), utf8.get(), -1);
    if (pango_layout_get_line_count(layout.get()) > static_cast<int>(maximumLines))
        throw ResourcePressure("Screen text exceeds the bounded line count");
    result.missingGlyphs = pango_layout_get_unknown_glyphs_count(layout.get());

    std::vector<Line> lines;
    lines.reserve(lineCount);
    double widest = 0, lineHeight = size;
    for (auto* entry = pango_layout_get_lines_readonly(layout.get()); entry; entry = entry->next) {
        auto* glyphs = static_cast<PangoLayoutLine*>(entry->data);
        PangoRectangle ink{}, logical{};
        pango_layout_line_get_extents(glyphs, &ink, &logical);
        constexpr double unit = 1.0 / PANGO_SCALE;
        const Bounds bounds{ink.x * unit, ink.y * unit,
                            ink.x * unit + ink.width * unit, ink.y * unit + ink.height * unit};
        widest = std::max(widest, ink.width * unit);
        lineHeight = std::max(lineHeight, logical.height * unit);
        lines.push_back({glyphs, bounds});
    }
    const auto maximumWidth = annotation.maxWidthPixels > 0 ? annotation.maxWidthPixels : 1024.;
    const auto targetWidth = std::min(maximumWidth * pixelsPerLogical.x, maximumDimension - 4.) - 2.;
    if (!(targetWidth > 0 && widest > 0)) return result;
    // Fit outlines, keeping the final raster at one texel per physical pixel.
    const double horizontalScale = std::min(pixelsPerLogical.x / pixelsPerLogical.y, targetWidth / widest);
    Bounds ink;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& box = lines[i].ink;
        if (!box.valid()) continue;
        ink.include({0, i * lineHeight + box.south});
        ink.include({(box.east - box.west) * horizontalScale, i * lineHeight + box.north});
    }
    if (!ink.valid()) return result;

    Bounds physical;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto& line = lines[i];
        const auto& box = line.ink;
        if (!box.valid()) continue;
        const auto offset = annotation.leftAligned ? box.west : box.center().x;
        const auto baselineX = anchor.x - offset * horizontalScale;
        line.origin = {annotation.leftAligned ? std::ceil(baselineX) : std::round(baselineX),
                       std::round(anchor.y - ink.center().y + i * lineHeight)};
        physical.include({line.origin.x + box.west * horizontalScale, line.origin.y + box.south});
        physical.include({line.origin.x + box.east * horizontalScale, line.origin.y + box.north});
    }
    const auto left = std::floor(physical.west) - 1;
    const auto top = std::floor(physical.south) - 1;
    const auto spanX = std::ceil(physical.east) + 1 - left;
    const auto spanY = std::ceil(physical.north) + 1 - top;
    if (!std::isfinite(spanX) || !std::isfinite(spanY) || spanX > maximumDimension ||
        spanY > maximumDimension) {
        throw ResourcePressure("Screen text exceeds the bounded image dimensions");
    }
    if (spanX < 1 || spanY < 1) return result;
    const auto widthPixels = static_cast<int>(spanX);
    const auto heightPixels = static_cast<int>(spanY);
    const auto stride = cairo_format_stride_for_width(CAIRO_FORMAT_A8, widthPixels);
    if (stride <= 0) throw ResourcePressure("Screen text has an invalid Cairo surface stride");
    auto surfaceCharge = reserve(resources, ResourceKind::preparation,
        static_cast<std::size_t>(stride) * heightPixels, priority);
    std::vector<std::uint8_t> alpha(static_cast<std::size_t>(stride) * heightPixels, 0);
    Surface surface(cairo_image_surface_create_for_data(alpha.data(), CAIRO_FORMAT_A8,
        widthPixels, heightPixels, stride), cairo_surface_destroy);
    check(cairo_surface_status(surface.get()));
    Context draw(cairo_create(surface.get()), cairo_destroy);
    check(cairo_status(draw.get()));
    cairo_set_font_options(draw.get(), fontOptions.get());
    cairo_scale(draw.get(), horizontalScale, 1);
    cairo_set_source_rgba(draw.get(), 1, 1, 1, 1);
    for (const auto& line : lines) {
        if (!line.ink.valid()) continue;
        cairo_move_to(draw.get(), (line.origin.x - left) / horizontalScale, line.origin.y - top);
        pango_cairo_show_layout_line(draw.get(), line.glyphs);
    }
    check(cairo_status(draw.get()));
    cairo_surface_flush(surface.get());
    check(cairo_surface_status(surface.get()));

    int x0 = widthPixels, y0 = heightPixels, x1 = 0, y1 = 0;
    for (int y = 0; y < heightPixels; ++y) {
        for (int x = 0; x < widthPixels; ++x) {
            if (!alpha[static_cast<std::size_t>(y) * stride + x]) continue;
            x0 = std::min(x0, x); y0 = std::min(y0, y);
            x1 = std::max(x1, x + 1); y1 = std::max(y1, y + 1);
        }
    }
    if (x1 <= x0 || y1 <= y0) return result;
    const auto imageWidth = static_cast<std::uint32_t>(x1 - x0);
    const auto imageHeight = static_cast<std::uint32_t>(y1 - y0);
    const auto bytes = static_cast<std::size_t>(imageWidth) * imageHeight * 4;
    result.charge = reserve(resources, ResourceKind::overlayRaster, sizeof(OverlayImage) + bytes, priority);
    auto image = std::make_shared<OverlayImage>();
    image->width = imageWidth;
    image->height = imageHeight;
    image->rgba.resize(bytes, 255);
    // Sample the glyph mask at a fixed fraction of the em so the bevel scales with DPI.
    const int bevel = std::max(1, static_cast<int>(std::round(size / 22)));
    auto coverage = [&](int x, int y) -> int {
        if (x < 0 || y < 0 || x >= widthPixels || y >= heightPixels) return 0;
        return alpha[static_cast<std::size_t>(y) * stride + x];
    };
    for (std::uint32_t y = 0; y < imageHeight; ++y) {
        for (std::uint32_t x = 0; x < imageWidth; ++x) {
            const int px = x0 + static_cast<int>(x), py = y0 + static_cast<int>(y);
            auto* pixel = image->rgba.data() + (static_cast<std::size_t>(y) * imageWidth + x) * 4;
            pixel[3] = static_cast<std::uint8_t>(coverage(px, py));
            if (!embossed || !pixel[3]) continue;
            // Light from the upper left. Keep the face translucent and the edges crisp.
            const int slope = coverage(px + bevel, py + bevel) - coverage(px - bevel, py - bevel);
            const int shade = 144 + (slope > 0 ? 111 : 134) * slope / 255;
            pixel[0] = pixel[1] = pixel[2] = static_cast<std::uint8_t>(shade);
            pixel[3] = static_cast<std::uint8_t>(pixel[3] * (88 + 125 * std::abs(slope) / 255) / 255);
        }
    }
    result.bounds = {(left + x0) / pixelsPerLogical.x, (top + y0) / pixelsPerLogical.y,
                      (left + x1) / pixelsPerLogical.x, (top + y1) / pixelsPerLogical.y};
    result.image = std::move(image);
    return result;
}

} // namespace chart
