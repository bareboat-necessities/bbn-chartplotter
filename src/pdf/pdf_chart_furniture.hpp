/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "pdf/chart_furniture_data.hpp"

#include <cairo.h>

#include <span>
#include <string_view>

namespace chart {

inline constexpr double pdf_furniture_margin = 24;
inline constexpr double pdf_furniture_sidebar_width = 264;
inline constexpr double pdf_furniture_minimum_height = 655;
inline constexpr double pdf_furniture_reference_width = 978;
inline constexpr double pdf_furniture_reference_height = 570;

void draw_pdf_chart_furniture(cairo_t* context, double chart_width, double points_per_metre,
                              std::string_view title, std::span<const ChartFurnitureData> cells,
                              std::optional<EncOrigin> magnetic_point);
void draw_pdf_furniture_reference(cairo_t* context);

} // namespace chart
