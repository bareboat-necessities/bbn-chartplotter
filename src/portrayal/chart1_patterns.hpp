/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/palette.hpp"
#include "portrayal/portrayal_settings.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace chart {

class S101GeometryPortrayal;
struct PortrayalAtlas;
struct PreparedCatalogue;

struct Chart1Dash {
    double start;
    double length;
};

struct Chart1LineSymbol {
    std::string glyph;
    double position{};
};

struct Chart1Stroke {
    std::string color;
    double width{};
    double offset{};
    double interval{};
    std::vector<Chart1Dash> dashes;
    std::vector<Chart1LineSymbol> symbols;
    float max_scale{};
};

struct Chart1Fill {
    std::string glyph;
    double repeat_x;
    double repeat_y;
    double stagger_x;
};

struct Chart1Patterns {
    PaletteColors palette;
    const PortrayalAtlas* symbol_atlas{};
    std::unordered_map<std::string, std::vector<Chart1Stroke>> lines;
    std::unordered_map<std::string, Chart1Fill> fills;
    std::shared_ptr<S101GeometryPortrayal> geometry_portrayal;
    bool runtimeDepthUnits{};
};

[[nodiscard]] std::optional<Chart1Fill> read_chart1_fill(const PortrayalAtlas& atlas, const std::string& name);

Chart1Patterns read_chart1_patterns(const std::filesystem::path& catalogue, const PortrayalSettings& settings);
// Prefer these: they reuse the catalogue the atlas was loaded with.
Chart1Patterns read_chart1_patterns(const PortrayalAtlas& atlas, const PortrayalSettings& settings);
Chart1Patterns read_chart1_patterns(std::shared_ptr<const PreparedCatalogue> catalogue,
                                    const PortrayalSettings& settings);

} // namespace chart
