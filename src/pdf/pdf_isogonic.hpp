/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <cairo.h>

#include <span>

namespace chart {

// Draw the visible parts of the encoded MAGVAR curves in the paper chart frame.
void draw_pdf_isogonics(cairo_t* context, std::span<const FeatureInfo> features,
                       double points_per_metre, double page_origin_x, double page_origin_y,
                       double clip_x, double clip_y, double clip_width, double clip_height);

} // namespace chart
