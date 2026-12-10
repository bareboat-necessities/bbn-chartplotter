/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_overlay.hpp"

#include <cairo.h>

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

struct Line {
    std::string text;
    cairo_text_extents_t extents{};
    Point origin{}; // Framebuffer pixels; baselines are snapped before drawing.
};

} // namespace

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
    cairo_select_font_face(context.get(), "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_scale(context.get(), pixelsPerLogical.x, pixelsPerLogical.y);

    std::vector<Line> lines;
    lines.reserve(lineCount);
    for (std::size_t start = 0;;) {
        const auto end = annotation.text.find('\n', start);
        lines.push_back({annotation.text.substr(start, end == std::string::npos ? end : end - start)});
        if (end == std::string::npos) break;
        start = end + 1;
    }

    auto measureLines = [&](double horizontalScale) {
        cairo_matrix_t matrix;
        cairo_matrix_init_scale(&matrix, fontSizePixels * horizontalScale, fontSizePixels);
        cairo_set_font_matrix(context.get(), &matrix);
        double width = 0;
        for (auto& line : lines) {
            cairo_text_extents(context.get(), line.text.c_str(), &line.extents);
            width = std::max(width, line.extents.width);
        }
        check(cairo_status(context.get()));
        return width;
    };
    const auto maximumWidth = annotation.maxWidthPixels > 0 ? annotation.maxWidthPixels : 1024.;
    // Leave room for the native antialiasing fringe and integer baseline snap.
    const auto availableWidth = std::min(maximumWidth, (maximumDimension - 4.) / pixelsPerLogical.x);
    const auto targetWidth = availableWidth - 2. / pixelsPerLogical.x;
    if (!(targetWidth > 0)) return result;
    auto width = measureLines(1);
    double horizontalScale = 1;
    if (width > targetWidth) {
        // Fit outlines before rasterization, not the resulting bitmap. Avoid
        // rounded glyph advances accumulating past the requested width when
        // an unusually long line needs to be compressed.
        cairo_font_options_set_hint_metrics(fontOptions.get(), CAIRO_HINT_METRICS_OFF);
        cairo_set_font_options(context.get(), fontOptions.get());
        for (int attempt = 0; attempt < 8 && width > targetWidth; ++attempt) {
            horizontalScale *= targetWidth / width;
            width = measureLines(horizontalScale);
        }
        if (width > availableWidth) {
            throw ResourcePressure("Screen text could not fit its bounded width");
        }
    }

    cairo_font_extents_t fontExtents{};
    cairo_font_extents(context.get(), &fontExtents);
    check(cairo_status(context.get()));
    const auto lineHeight = std::max(fontSizePixels, fontExtents.height);
    Bounds ink;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& extents = lines[i].extents;
        if (!(extents.width > 0 && extents.height > 0)) continue;
        ink.include({0, i * lineHeight + extents.y_bearing});
        ink.include({extents.width, i * lineHeight + extents.y_bearing + extents.height});
    }
    if (!ink.valid()) return result;

    Bounds physical;
    const auto verticalOffset = anchor.y - ink.center().y * pixelsPerLogical.y;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto& line = lines[i];
        const auto& extents = line.extents;
        const auto offset = extents.x_bearing + (annotation.leftAligned ? 0 : extents.width * .5);
        const auto baselineX = anchor.x - offset * pixelsPerLogical.x;
        line.origin = {annotation.leftAligned ? std::ceil(baselineX) : std::round(baselineX),
                       std::round(verticalOffset + i * lineHeight * pixelsPerLogical.y)};
        if (!(extents.width > 0 && extents.height > 0)) continue;
        physical.include({line.origin.x + extents.x_bearing * pixelsPerLogical.x,
                           line.origin.y + extents.y_bearing * pixelsPerLogical.y});
        physical.include({line.origin.x + (extents.x_bearing + extents.width) * pixelsPerLogical.x,
                           line.origin.y + (extents.y_bearing + extents.height) * pixelsPerLogical.y});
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
    cairo_select_font_face(draw.get(), "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_scale(draw.get(), pixelsPerLogical.x, pixelsPerLogical.y);
    cairo_matrix_t matrix;
    cairo_matrix_init_scale(&matrix, fontSizePixels * horizontalScale, fontSizePixels);
    cairo_set_font_matrix(draw.get(), &matrix);
    cairo_set_source_rgba(draw.get(), 1, 1, 1, 1);
    for (const auto& line : lines) {
        cairo_move_to(draw.get(), (line.origin.x - left) / pixelsPerLogical.x,
                                 (line.origin.y - top) / pixelsPerLogical.y);
        cairo_show_text(draw.get(), line.text.c_str());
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
    for (std::uint32_t y = 0; y < imageHeight; ++y) {
        for (std::uint32_t x = 0; x < imageWidth; ++x) {
            image->rgba[(static_cast<std::size_t>(y) * imageWidth + x) * 4 + 3] =
                alpha[(static_cast<std::size_t>(y) + y0) * stride + x + x0];
        }
    }
    result.bounds = {(left + x0) / pixelsPerLogical.x, (top + y0) / pixelsPerLogical.y,
                      (left + x1) / pixelsPerLogical.x, (top + y1) / pixelsPerLogical.y};
    result.image = std::move(image);
    return result;
}

} // namespace chart
