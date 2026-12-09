/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "noaa/noaa_cell.hpp"

#include <stdexcept>

namespace chart {

std::string normalizeNoaaCell(std::string_view cell) {
    if (cell.size() != 8) {
        throw std::runtime_error("Expected an eight-character NOAA ENC identifier such as US5BOSCD");
    }
    std::string id(cell);
    for (auto& ch : id) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }
    if (!id.starts_with("US") || id[2] < '1' || id[2] > '6' ||
        id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos) {
        throw std::runtime_error("Invalid NOAA ENC identifier: " + id);
    }
    return id;
}

} // namespace chart
