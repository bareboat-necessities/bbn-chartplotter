#pragma once

#include "core/chart.hpp"
#include "core/chart_layers.hpp"
#include "portrayal/palette.hpp"
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <string_view>

namespace chart {
// Keep these five reserved indices in sync with chart.vert. Only OSEA
// depth polygons use them. Other providers keep the ordinary S-101 tokens.
inline constexpr std::array oseaDepthNames{"DEPIT", "DEPVS", "DEPMS", "DEPMD", "DEPDW"};
inline constexpr unsigned oseaDepthFirst = communityWaterPaletteIndex - oseaDepthNames.size();
static_assert(oseaDepthFirst == 245);

// Soften saturated shallows and black deep water toward the active
// community palette. Keep the survey glyph and drying areas unchanged.
constexpr std::uint32_t oseaWaterTint(std::uint32_t depth, std::uint32_t water) {
    auto channel = [=](unsigned shift) {
        return (2 * ((depth >> shift) & 255u) + ((water >> shift) & 255u) + 1) / 3;
    };
    return color(channel(0), channel(8), channel(16), depth >> 24);
}

inline std::uint32_t oseaDepthFill(const PaletteColors& tokens, std::uint32_t fill) {
    if ((fill & 0xffffu) != (paletteToken(0) & 0xffffu)) return fill;
    for (unsigned i = 0; i < oseaDepthNames.size(); ++i) {
        if (((tokens.color(oseaDepthNames[i]) ^ fill) & 0xffffffu) == 0)
            return paletteToken(oseaDepthFirst + i, fill >> 24);
    }
    return fill;
}

// Short isolines from interpolated grids can be smaller than one display
// pixel. Defer until about 2 mm across. Never cut an open path at a seam.
// Require enough screen space for units and the model qualifier.
// Quantize visibility like contour loops to avoid a batch per segment.
constexpr float oseaContourLabelScale(double spanMetres, double labelMetres = .018) {
    for (float scale : {700000.f, 350000.f, 180000.f, 90000.f, 45000.f, 22000.f, 11000.f, 5500.f})
        if (spanMetres >= scale * labelMetres) return scale;
    return 0;
}

// Source contours are always metres. Round toward the shallower value, one
// decimal at most, so a converted label never overstates the depth.
inline std::string oseaContourLabel(double metres, SoundingUnit unit, std::string_view reference = {}) {
    const double scale = unit == SoundingUnit::feet ? 1 : 10;
    const auto depth = std::floor(displaySoundingDepth(metres, unit) * scale + 1.e-6) / scale;
    return std::format("{} {}{}", depth == 0 ? 0. : depth,
                       unit == SoundingUnit::feet ? "ft" : unit == SoundingUnit::fathoms ? "fm" : "m", reference);
}

constexpr float oseaContourScale(double spanMetres) {
    // Use a few shared cutoffs so each loop does not create a render batch.
    for (float scale : {65000.f, 32000.f, 16000.f, 8000.f, 4000.f, 2500.f, 1000.f})
        if (spanMetres >= scale * .002) return scale;
    return 500;
}

inline bool oseaTileEdge(double lon, double lat) {
    return std::abs(lon * 4 - std::round(lon * 4)) < 1.e-8 ||
           std::abs(lat * 4 - std::round(lat * 4)) < 1.e-8;
}
}
