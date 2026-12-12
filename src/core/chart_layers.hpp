/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/scale_visibility.hpp"

#include <array>
#include <cstdint>

namespace chart {

enum class ChartLayer : std::uint8_t {
    coverage, areas, contours, symbols, soundings, coastline,
    basemapWater, basemapLand, basemapInlandWater, basemapCoastline
};
enum class SoundingUnit : std::uint8_t { metres, feet, fathoms, any };
inline constexpr std::array soundingUnits{SoundingUnit::metres, SoundingUnit::feet, SoundingUnit::fathoms};

constexpr unsigned layerBit(ChartLayer layer) { return 1U << static_cast<unsigned>(layer); }
inline constexpr unsigned nauticalChartLayers = (layerBit(ChartLayer::coastline) << 1U) - 1U;
inline constexpr unsigned allChartLayers = (layerBit(ChartLayer::basemapCoastline) << 1U) - 1U;

// Source depths and safety settings remain metres. Convert the portrayed value only.
constexpr double displaySoundingDepth(double metres, SoundingUnit unit) {
    switch (unit) {
    case SoundingUnit::any:
    case SoundingUnit::metres: return metres;
    case SoundingUnit::feet: return metres / 0.3048;
    case SoundingUnit::fathoms: return metres / 1.8288;
    }
    return metres;
}

struct ChartDisplay {
    unsigned layers{allChartLayers};
    SoundingUnit soundingUnit{SoundingUnit::metres};
    VisibilitySettings visibility{};

    [[nodiscard]] bool shows(ChartLayer layer, SoundingUnit unit = SoundingUnit::any) const {
        return (layers & layerBit(layer)) != 0 && (unit == SoundingUnit::any || unit == soundingUnit);
    }

    // Raster and terrain are composite depictions. An inspection view draws
    // its selected vector layers without either composite obscuring them.
    [[nodiscard]] bool inspecting() const {
        constexpr auto exceptSoundings = nauticalChartLayers & ~layerBit(ChartLayer::soundings);
        return (layers & exceptSoundings) != exceptSoundings;
    }

    bool operator==(const ChartDisplay&) const = default;
};

} // namespace chart
