/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "legacy_cm93v2/dictionary.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chart::cm93 {

// A chart cell in the BBN cache. It keeps the original files, so a better
// reader needs no second import, and the dictionary entries that they use.
struct Package {
    struct Part {
        char name{'0'};
        std::vector<std::uint8_t> bytes; // As in the CM93 file.
    };

    std::string cell;
    bool applyOffsets{}; // Take off the position offsets that the files state.
    Dictionary dictionary;
    std::vector<Part> parts;
};

inline constexpr std::size_t maxCellFileBytes = 64U << 20;

void writePackage(const std::filesystem::path& path, const Package& package);
// Throws std::runtime_error unless the file is a complete package.
[[nodiscard]] Package readPackage(const std::filesystem::path& path);
// The size of the uncompressed contents, or zero unless the file is a package.
[[nodiscard]] std::size_t packageContentBytes(const std::filesystem::path& path);

} // namespace chart::cm93
