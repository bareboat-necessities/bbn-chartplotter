/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct _cairo;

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

namespace basic_enc_detail {

inline constexpr std::uint32_t landFill = color(206, 197, 138);
inline constexpr std::uint32_t landDetail = color(176, 158, 86);
inline constexpr std::uint32_t ink = color(25, 46, 56);
inline constexpr std::uint32_t purple = color(151, 47, 127);

// The outline of one part, in logical pixels with Y up. The origin is the
// charted position. Every part of the atlas comes from here.
struct SymbolDrawing {
    std::string name;
    std::function<void(_cairo*)> paint;
};
std::vector<SymbolDrawing> symbolDrawings();

inline constexpr double symbolBarLength = 16;

// One tinted part of a symbol, painted over the earlier ones.
struct SymbolLayer {
    std::string part;
    std::uint32_t tint{};
    Point at{};
    double scale{1};
    double bearing{}; // Clockwise, in degrees.
};
using SymbolLayers = std::vector<SymbolLayer>;

// Attribute values are S-57 codes, and zero is unknown.
struct AidColors {
    std::vector<std::uint32_t> tints; // Empty when the chart gives no color.
    int pattern{};
};
SymbolLayers buoySymbol(int shape, const AidColors& colors);
SymbolLayers beaconSymbol(int shape, const AidColors& colors);
SymbolLayers lightFloatSymbol(const AidColors& colors);
SymbolLayers lightVesselSymbol(const AidColors& colors);
SymbolLayers topmarkSymbol(int shape, const AidColors& colors, bool attached);
SymbolLayers lighthouseSymbol(const AidColors& colors);
SymbolLayers landmarkSymbol(int category);
enum class LightKind { flare, flood, strip };
SymbolLayers lightSymbol(LightKind kind, std::uint32_t tint, double bearing = 0);
SymbolLayers mooringSymbol(int category);
enum class Hazard { rock, wreck, obstruction };
// The category is CATWRK or CATOBS. Water is the fill of a danger that is shoal
// or of unknown depth, and zero for one that is deep enough.
SymbolLayers hazardSymbol(Hazard hazard, int waterLevel, int category, std::uint32_t water);
SymbolLayers isletSymbol();
SymbolLayers anchorSymbol();
SymbolLayers berthSymbol();
SymbolLayers pilotSymbol();
SymbolLayers radarBeaconSymbol();
SymbolLayers fogSignalSymbol();
// What an area or a point warns of or forbids. Several signs stand side by side.
enum class Sign {
    noEntry, noAnchoring, noFishing, restricted, information, caution, anchorage, cable, pipeline, fishing,
    fishStakes, marineFarm, callingPoint, ledge, turbulence, sandWaves, weed, spring, floating, ice, magneticAnomaly
};
inline constexpr int signCount = static_cast<int>(Sign::magneticAnomaly) + 1;
SymbolLayers signRow(std::span<const Sign> signs);

} // namespace basic_enc_detail

} // namespace chart
