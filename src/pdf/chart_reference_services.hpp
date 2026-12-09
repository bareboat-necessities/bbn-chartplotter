/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cairo.h>

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace chart {

struct MarinaFacility {
    std::string name;
    std::vector<int> categories;
};

std::vector<MarinaFacility> read_marina_facilities(const std::filesystem::path& cell);

// The height includes the title, the column headings and all supplied rows.
// Pass a range of rows that fits on the current page.
double pdf_marina_facilities_height(cairo_t* context, std::span<const MarinaFacility> facilities, double width);
double draw_pdf_marina_facilities(cairo_t* context, std::span<const MarinaFacility> facilities,
                                 double x, double y, double width);

} // namespace chart
