/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "raster/bsb_chart.hpp"

#include <span>

class GDALRasterBand;

namespace chart::bsb {

using Pixel = std::array<std::uint8_t, 4>;
using Palette = std::array<Pixel, 256>;

// Grid nodes are inverse-projected pixel corners, including a one-cell
// neighborhood on all sides. The cutline is in output pixel coordinates.
bool filterStrip(GDALRasterBand& band, const Palette& palette, std::span<const Point> grid,
                 std::span<const Point> cutline, Raster& output, unsigned first, unsigned rows,
                 RasterScaling scaling, ResourceReservation& work, std::stop_token stop);

} // namespace chart::bsb
