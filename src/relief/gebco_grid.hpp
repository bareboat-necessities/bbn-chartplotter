/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

inline constexpr std::string_view gebco2026Attribution =
    "GEBCO Compilation Group (2026), GEBCO 2026 Grid, doi:10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa";

inline constexpr std::string_view gebco2026GlobalUrl =
    "https://dap.ceda.ac.uk/thredds/fileServer/bodc/gebco/global/gebco_2026/"
    "ice_surface_elevation/netcdf/GEBCO_2026.nc";

// Bounds are WGS84 longitude/latitude, within one world copy.
std::string gebcoSubsetUrl(Bounds geographic, unsigned stride = 1);
std::string gebcoTypeIdentifierSubsetUrl(Bounds geographic, unsigned stride = 1);

struct GebcoTypeIdentifiers {
    std::filesystem::path path;
    std::string identity;
    bool operator==(const GebcoTypeIdentifiers&) const = default;
};

std::filesystem::path gebcoTypeIdentifierPath(const std::filesystem::path& elevation);
std::string gebcoTypeIdentifierIdentity(const std::filesystem::path& path);
bool validGebcoTypeIdentifiers(const std::filesystem::path& elevation,
                               const std::filesystem::path& identifiers, std::stop_token stop = {});

// Samples the category of the closest native cell. A 1 means GEBCO lists
// a direct source. Missing, mixed and unknown classes yield 0, and an
// unavailable or mismatched companion yields an empty result.
std::vector<std::uint8_t> sampleGebcoDirectCells(const std::filesystem::path& elevation,
    const GebcoTypeIdentifiers& identifiers, Point northwest, double step, int width, std::stop_token stop = {});

} // namespace chart
