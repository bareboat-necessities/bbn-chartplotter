/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>

namespace chart {

enum class ChartLayer : std::uint8_t { coverage, areas, contours, symbols, soundings, coastline };
enum class SoundingUnit : std::uint8_t { metres, feet, fathoms };

constexpr unsigned layerBit(ChartLayer layer) { return 1U << static_cast<unsigned>(layer); }
inline constexpr unsigned allChartLayers = (layerBit(ChartLayer::coastline) << 1U) - 1U;

// Source depths and safety settings remain metres. This conversion is solely
// for the numbers printed on the sounding layer.
constexpr double displaySoundingDepth(double metres, SoundingUnit unit) {
    switch (unit) {
    case SoundingUnit::metres: return metres;
    case SoundingUnit::feet: return metres / 0.3048;
    case SoundingUnit::fathoms: return metres / 1.8288;
    }
    return metres;
}

struct ChartDisplay {
    unsigned layers{allChartLayers};
    SoundingUnit soundingUnit{SoundingUnit::metres};

    [[nodiscard]] bool shows(ChartLayer layer, SoundingUnit unit = SoundingUnit::metres) const {
        return (layers & layerBit(layer)) != 0 && (layer != ChartLayer::soundings || unit == soundingUnit);
    }

    // Raster and terrain are composite depictions. An inspection view draws
    // its selected vector layers without either composite obscuring them.
    [[nodiscard]] bool inspecting() const {
        constexpr auto exceptSoundings = allChartLayers & ~layerBit(ChartLayer::soundings);
        return (layers & exceptSoundings) != exceptSoundings;
    }

    bool operator==(const ChartDisplay&) const = default;
};

} // namespace chart
