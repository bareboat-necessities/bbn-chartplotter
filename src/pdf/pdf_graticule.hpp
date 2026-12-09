/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cairo.h>

namespace chart {

struct EncOrigin;

inline constexpr double pdf_graticule_margin = 32.0;

// Coordinates and scale on the Cairo page, with the projected origin at
// (origin_x, origin_y). The chart's northing increases towards the page top.
struct PdfGraticuleFrame {
    double left;
    double top;
    double right;
    double bottom;
    double origin_x;
    double origin_y;
    double points_per_metre;
};

// Draw grid lines over area fills, then the border over the completed chart.
void draw_pdf_graticule(cairo_t* context, EncOrigin origin, const PdfGraticuleFrame& frame, bool border);

} // namespace chart
