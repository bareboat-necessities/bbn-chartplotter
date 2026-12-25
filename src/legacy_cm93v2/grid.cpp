/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/grid.hpp"

#include <algorithm>

namespace chart::cm93 {
namespace {

constexpr std::size_t positionDigits = 8;
constexpr int latitudeRows = 540; // Thirds of a degree from pole to pole.
constexpr int longitudeColumns = 1080;

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

bool gridPosition(std::string_view digits) {
    if (digits.size() != positionDigits || !std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; })) {
        return false;
    }
    const auto number = [](std::string_view text) {
        int value{};
        for (const auto c : text) value = value * 10 + (c - '0');
        return value;
    };
    return number(digits.substr(0, 4)) <= latitudeRows && number(digits.substr(4)) < longitudeColumns;
}

} // namespace

std::optional<CellFile> cellFile(const std::filesystem::path& path) {
    auto name = path.filename().string();
    std::ranges::transform(name, name.begin(), upper);
    CellFile file;
    if (name.ends_with(".XZ")) {
        file.compressed = true;
        name.resize(name.size() - 3);
    }
    if (name.size() != positionDigits + 2 || name[positionDigits] != '.' || !scaleOf(name.back())) return std::nullopt;
    // The latitude never needs its first digit, which numbers the parts.
    file.part = name.front();
    if (file.part != '0' && !(file.part >= 'A' && file.part <= 'Z')) return std::nullopt;
    name.front() = '0';
    file.cell = name.back() + name.substr(0, positionDigits);
    if (!gridPosition(std::string_view(file.cell).substr(1))) return std::nullopt;
    return file;
}

const Scale* cellScale(std::string_view cell) {
    return cell.size() == positionDigits + 1 && gridPosition(cell.substr(1)) ? scaleOf(cell.front()) : nullptr;
}

} // namespace chart::cm93
