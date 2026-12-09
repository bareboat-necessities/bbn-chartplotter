/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/palette.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>

namespace chart {

inline constexpr float portrayal_pixels_per_mm = 96.0F / 25.4F;
inline constexpr int portrayal_raster_pixels_per_mm = 8;

struct CatalogueSymbols {
    std::string stylesheet;
    std::unordered_map<std::string, std::string> svg;
};

inline std::string chart1_glyph_name(char32_t code, bool magenta) {
    return (magenta ? "$M_" : "$G_") + std::to_string(static_cast<unsigned>(code));
}

// The parts of the verified IHO catalogue that portrayal reads on every run,
// extracted once. The Lua rules are also kept as bytecode for the Lua library
// this program runs with, so a state compiles nothing it does not load.
struct PreparedCatalogue {
    std::unordered_map<std::string, std::string> rules;        // Rule module -> Lua source
    std::unordered_map<std::string, std::string> bytecode;     // Rule module -> lua_dump output
    std::unordered_map<std::string, std::string> patterns;     // Catalogue path -> line style or area fill XML
    std::unordered_map<std::string, std::string> stylesheets;  // Palette name -> SVG stylesheet
};

// The prepared catalogue for this ZIP, read and verified at most once per process.
std::shared_ptr<const PreparedCatalogue> prepared_catalogue(const std::filesystem::path& catalogue);
// Compile each Lua rule and return its bytecode, keyed like the sources.
std::unordered_map<std::string, std::string> compile_catalogue_rules(
    const std::unordered_map<std::string, std::string>& rules);
// Names the Lua release and number formats the bytecode was made for.
std::string catalogue_bytecode_tag();
// Whether the running Lua library still produces the stored bytecode.
bool catalogue_bytecode_current(const PreparedCatalogue& catalogue);

std::unordered_map<std::string, std::string> load_catalogue_rules(
    const std::filesystem::path& path);
std::unordered_map<std::string, std::string> load_catalogue_chart1_patterns(
    const std::filesystem::path& path);
CatalogueSymbols load_catalogue_symbols(const std::filesystem::path& path, ChartPalette palette);

} // namespace chart
