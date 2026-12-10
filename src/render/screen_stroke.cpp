/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_overlay.hpp"

#include <cairo.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace chart {
namespace {

constexpr std::size_t maximumPoints = 4096;
constexpr int maximumDimension = 4096;
constexpr std::size_t maximumPixels = 4U * 1024U * 1024U;

bool finite(Point point) { return std::isfinite(point.x) && std::isfinite(point.y); }

ResourceReservation reserve(ResourceManager* resources, ResourceKind kind, std::size_t bytes,
                            Priority priority) {
    if (!resources) return {};
    auto charge = resources->tryReserve(kind, bytes, priority);
    if (!charge) throw ResourcePressure("Screen stroke exceeds the managed raster budget");
    return std::move(*charge);
}

void check(cairo_status_t status) {
    if (status == CAIRO_STATUS_SUCCESS) return;
    if (status == CAIRO_STATUS_NO_MEMORY) throw ResourcePressure("Screen stroke Cairo allocation failed");
    throw std::runtime_error(std::string("Screen stroke: ") + cairo_status_to_string(status));
}

} // namespace

ScreenOverlayRaster rasterizeScreenStroke(const OverlayScreenPath& path, double lineWidthPixels,
                                          Point pixelsPerLogical, ResourceManager* resources,
                                          Priority priority) {
    if (!std::isfinite(lineWidthPixels) || lineWidthPixels < 0 || !finite(pixelsPerLogical) ||
        pixelsPerLogical.x <= 0 || pixelsPerLogical.y <= 0 ||
        path.points.size() < (path.closed ? 3U : 2U)) {
        throw std::invalid_argument("Invalid screen stroke");
    }
    if (lineWidthPixels == 0) return {};
    if (path.points.size() > maximumPoints) throw ResourcePressure("Screen stroke path exceeds the work limit");

    Bounds pathBounds;
    for (const auto point : path.points) {
        if (!finite(point)) throw std::invalid_argument("Invalid screen stroke point");
        pathBounds.include(point);
    }
    // Round joins and caps stay within half a line width of the input path.
    // Align the image to physical pixel boundaries, retaining one fully clear
    // texel around the coverage so linear sampling cannot smear its edge.
    const auto half = lineWidthPixels * .5;
    const Bounds pixels{
        std::floor((pathBounds.west - half) * pixelsPerLogical.x) - 1,
        std::floor((pathBounds.south - half) * pixelsPerLogical.y) - 1,
        std::ceil((pathBounds.east + half) * pixelsPerLogical.x) + 1,
        std::ceil((pathBounds.north + half) * pixelsPerLogical.y) + 1};
    const auto spanX = pixels.east - pixels.west;
    const auto spanY = pixels.north - pixels.south;
    if (!std::isfinite(pixels.west) || !std::isfinite(pixels.south) ||
        !std::isfinite(pixels.east) || !std::isfinite(pixels.north) ||
        !(spanX >= 1 && spanX <= maximumDimension && spanY >= 1 && spanY <= maximumDimension)) {
        throw ResourcePressure("Screen stroke raster exceeds the dimension limit");
    }
    const auto width = static_cast<int>(spanX);
    const auto height = static_cast<int>(spanY);
    const auto count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    if (count > maximumPixels) throw ResourcePressure("Screen stroke raster exceeds the pixel limit");
    const int stride = cairo_format_stride_for_width(CAIRO_FORMAT_A8, width);
    if (stride < 0) throw ResourcePressure("Screen stroke has an unsupported raster stride");
    const auto maskBytes = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);

    ScreenOverlayRaster result;
    result.bounds = {pixels.west / pixelsPerLogical.x, pixels.south / pixelsPerLogical.y,
                     pixels.east / pixelsPerLogical.x, pixels.north / pixelsPerLogical.y};
    if (!std::isfinite(result.bounds.west) || !std::isfinite(result.bounds.south) ||
        !std::isfinite(result.bounds.east) || !std::isfinite(result.bounds.north)) {
        throw std::invalid_argument("Invalid screen stroke pixel scale");
    }
    result.charge = reserve(resources, ResourceKind::overlayRaster,
                            sizeof(OverlayImage) + count * 4, priority);
    // Admit the explicit A8 buffer and a conservative allowance for Cairo's
    // path, joins, scan conversion and context before creating any of them.
    auto temporary = reserve(resources, ResourceKind::query,
                             maskBytes + path.points.size() * 512 + static_cast<std::size_t>(width) * 32 + 16384,
                             priority);
    std::vector<std::uint8_t> mask(maskBytes, 0);
    const std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> surface(
        cairo_image_surface_create_for_data(mask.data(), CAIRO_FORMAT_A8, width, height, stride),
        cairo_surface_destroy);
    check(cairo_surface_status(surface.get()));
    const std::unique_ptr<cairo_t, decltype(&cairo_destroy)> context(cairo_create(surface.get()), cairo_destroy);
    check(cairo_status(context.get()));
    cairo_set_antialias(context.get(), CAIRO_ANTIALIAS_GRAY);
    cairo_set_line_join(context.get(), CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(context.get(), CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(context.get(), lineWidthPixels);
    cairo_set_source_rgba(context.get(), 1, 1, 1, 1);
    cairo_scale(context.get(), pixelsPerLogical.x, pixelsPerLogical.y);
    // Subtract the image origin before passing coordinates to Cairo. Large
    // absolute viewport positions then cannot exhaust its fixed-point range.
    const auto local = [&](Point point) {
        return Point{point.x - result.bounds.west, point.y - result.bounds.south};
    };
    const auto first = local(path.points.front());
    cairo_move_to(context.get(), first.x, first.y);
    for (std::size_t i = 1; i < path.points.size(); ++i) {
        const auto point = local(path.points[i]);
        cairo_line_to(context.get(), point.x, point.y);
    }
    if (path.closed) cairo_close_path(context.get());
    // Stroke the complete connected path once, so adjacent antialiased
    // segments form one coverage mask instead of overlapping alpha fringes.
    cairo_stroke(context.get());
    check(cairo_status(context.get()));
    cairo_surface_flush(surface.get());
    check(cairo_surface_status(surface.get()));

    auto image = std::make_shared<OverlayImage>();
    image->width = static_cast<std::uint32_t>(width);
    image->height = static_cast<std::uint32_t>(height);
    image->rgba.resize(count * 4, 255);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            image->rgba[(static_cast<std::size_t>(y) * width + x) * 4 + 3] =
                mask[static_cast<std::size_t>(y) * stride + x];
        }
    }
    result.image = std::move(image);
    return result;
}

} // namespace chart
