/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/overlays.hpp"
#include "scheduler/resource_manager.hpp"

#include <string_view>

namespace chart {

// Straight-alpha RGBA coverage, white except for embossed shading and filled shapes.
// Bounds are aligned to framebuffer pixels and expressed in SDL logical pixels. The
// draw supplies the opacity, and the ink color unless the image already carries its
// own; the retained charge follows the immutable image.
struct ScreenOverlayRaster {
    Bounds bounds;
    std::shared_ptr<const OverlayImage> image;
    ResourceReservation charge;
    unsigned missingGlyphs{};
};

// Width of one UTF-8 code point for fixed-column inspection panels.
unsigned screenCharacterColumns(std::string_view character);

ScreenOverlayRaster rasterizeScreenText(const OverlayAnnotation& annotation, double fontSizePixels,
                                        Point pixelsPerLogical, ResourceManager* resources,
                                        Priority priority);
ScreenOverlayRaster rasterizeScreenStroke(const OverlayScreenPath& path, double lineWidthPixels,
                                          Point pixelsPerLogical, ResourceManager* resources,
                                          Priority priority);
// Fill and outline in their own colors, so the image needs only the style's opacity.
ScreenOverlayRaster rasterizeScreenShape(const OverlayScreenPath& path, const OverlayStyle& style,
                                         Point pixelsPerLogical, ResourceManager* resources,
                                         Priority priority);
// Axis-aligned boxes stay crisp as triangles. Slanted and curved edges would
// alias in a render pass with one Vulkan sample.
bool needsShapeCoverage(const OverlayScreenPath& path);

} // namespace chart
