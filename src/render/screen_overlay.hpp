/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/overlays.hpp"
#include "scheduler/resource_manager.hpp"

namespace chart {

// A grayscale coverage mask in straight-alpha white RGBA. Bounds are aligned
// to framebuffer pixels and expressed in SDL logical pixels. The draw supplies
// the ink color and opacity; the retained charge follows the immutable image.
struct ScreenOverlayRaster {
    Bounds bounds;
    std::shared_ptr<const OverlayImage> image;
    ResourceReservation charge;
};

ScreenOverlayRaster rasterizeScreenText(const OverlayAnnotation& annotation, double fontSizePixels,
                                        Point pixelsPerLogical, ResourceManager* resources,
                                        Priority priority);
ScreenOverlayRaster rasterizeScreenStroke(const OverlayScreenPath& path, double lineWidthPixels,
                                          Point pixelsPerLogical, ResourceManager* resources,
                                          Priority priority);

} // namespace chart
