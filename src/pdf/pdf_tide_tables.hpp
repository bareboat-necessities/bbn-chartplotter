/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cairo.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace chart {

struct TideStationLevels {
    std::string station;
    double latitude;
    double longitude;
    std::string datum;
    std::string units;
    std::array<std::string, 3> heights; // MHHW, MHW, MLW, in the supplied precision.
};

struct TidalStreamValue {
    std::optional<int> direction_degrees;
    std::string rate_knots;
};

struct TidalStreamPanel {
    std::string location;
    std::string reference_station;
    std::string station_number;
    std::string water_level;
    std::string tide_type;
    std::string source_cell;
    std::array<TidalStreamValue, 13> hours; // Six hours before through six hours after.
};

struct PdfTideTables {
    std::vector<TideStationLevels> stations;
    std::vector<TidalStreamPanel> streams;
    std::string station_source;
};

inline constexpr double pdf_tide_table_width = 978;
inline constexpr double pdf_tide_table_height = 570;

PdfTideTables read_pdf_tide_tables(std::span<const std::filesystem::path> cells,
                                 const std::filesystem::path& station_csv = {});
std::size_t pdf_tide_table_page_count(const PdfTideTables& tables);
void draw_pdf_tide_table_page(cairo_t* context, const PdfTideTables& tables, std::size_t page);

} // namespace chart
