/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

namespace chart {

struct Raster {
    Bounds bounds;
    std::uint32_t width{};
    std::uint32_t height{};
    // Straight-alpha RGBA8 in sRGB, from the north edge to the south edge.
    std::vector<std::uint8_t> rgba;
};

// One prepared Web Mercator window of an immutable chart generation.
struct ChartRasterPage {
    Raster raster;
    double metresPerPixel{};
    double requestedMetresPerPixel{};
    std::string title;
    std::string producer;
    std::string edition;
    std::string revision;
    std::string publicationDate;
    std::string notice;
    std::string terms;
};

} // namespace chart
