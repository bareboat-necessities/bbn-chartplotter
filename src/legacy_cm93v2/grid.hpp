/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace chart::cm93 {

// CM93 names its scales by letter. The bands are the ENC usage bands closest
// in purpose. They are fixed, because a 1:200,000 cell is a coastal chart
// although its scale would also fit the approach band.
struct Scale {
    char letter;
    std::uint32_t denominator;
    unsigned usageBand;
    double cellSize; // Degrees of longitude and latitude.
};

inline constexpr std::array<Scale, 8> scales{{
    {'Z', 20'000'000, 1, 40}, {'A', 3'000'000, 1, 20}, {'B', 1'000'000, 2, 10}, {'C', 200'000, 3, 4},
    {'D', 100'000, 4, 1}, {'E', 50'000, 5, 1.0 / 3}, {'F', 20'000, 5, 1.0 / 3}, {'G', 7'500, 6, 1.0 / 3},
}};

[[nodiscard]] constexpr const Scale* scaleOf(char letter) {
    for (const auto& scale : scales) {
        if (scale.letter == letter) return &scale;
    }
    return nullptr;
}

// One file of a chart cell. The base file is part '0'. Further files 'A', 'B'
// and so on add detail to the same grid square.
struct CellFile {
    std::string cell; // Scale letter and grid position, as in C02940708.
    char part{'0'};
    bool compressed{}; // An .xz file.
};

// Reads the identity from a name such as 02940708.C or A2940708.c.xz.
[[nodiscard]] std::optional<CellFile> cellFile(const std::filesystem::path& path);

// The scale of a cell identity, or null for any other text.
[[nodiscard]] const Scale* cellScale(std::string_view cell);

} // namespace chart::cm93
