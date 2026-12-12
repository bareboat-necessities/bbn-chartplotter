/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <string>
#include <string_view>

namespace chart {

inline constexpr std::string_view gebco2026Attribution =
    "GEBCO Compilation Group (2026), GEBCO 2026 Grid, doi:10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa";

inline constexpr std::string_view gebco2026GlobalUrl =
    "https://dap.ceda.ac.uk/thredds/fileServer/bodc/gebco/global/gebco_2026/"
    "ice_surface_elevation/netcdf/GEBCO_2026.nc";

// Bounds are WGS84 longitude/latitude, within one world copy.
std::string gebcoSubsetUrl(Bounds geographic, unsigned stride = 1);

} // namespace chart
