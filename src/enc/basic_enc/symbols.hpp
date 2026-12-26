/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace chart {

// Symbols and text for S-57 charts while the IHO portrayal catalogue is missing.
// Each part is a white mask with smooth edges, and vertex colors tint it. One
// part can thus serve every color, and stays upright when the chart turns.
class BasicSymbols {
public:
    // Position in the atlas. Sizes are logical pixels. The anchor is measured
    // from the upper left corner of the part.
    struct Part {
        Point size;
        Point anchor;
        float u0{}, v0{}, u1{}, v1{};
        double advance{};
    };

    // Letters have this em size, like the normal text of the catalogue.
    static constexpr double textSize = 3.51 * 96 / 25.4;
    // The colors of a striped body change at multiples of one sixtieth.
    static constexpr unsigned bandUnits = 60;
    static constexpr unsigned maximumBands = 6;

    // Drawn once, at the first use.
    static const BasicSymbols& get();

    [[nodiscard]] const Part& part(std::string_view name) const;
    [[nodiscard]] const Part& glyph(char32_t code) const;
    [[nodiscard]] const std::shared_ptr<const SymbolAtlas>& atlas() const { return atlas_; }

    // Names the prepared charts that fit this atlas and this way of drawing.
    [[nodiscard]] std::string configuration() const;

private:
    BasicSymbols();

    std::map<std::string, Part, std::less<>> parts_;
    std::unordered_map<char32_t, Part> glyphs_;
    std::shared_ptr<const SymbolAtlas> atlas_;
};

} // namespace chart
