/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace chart {

struct MagneticVariation {
    double degrees_east{};
    std::optional<int> reference_year;
    std::optional<double> annual_minutes_east;
    std::string location;
    std::optional<EncOrigin> position;

    bool operator==(const MagneticVariation&) const = default;
};

struct ChartFurnitureData {
    std::string cell_name;
    std::string edition;
    std::string update_number;
    std::string issue_date;
    std::optional<int> compilation_scale;
    std::string horizontal_datum;
    std::string sounding_datum;
    std::string height_datum;
    std::vector<MagneticVariation> magnetic_variations;
};

ChartFurnitureData read_chart_furniture_data(const std::filesystem::path& base_cell);

} // namespace chart
