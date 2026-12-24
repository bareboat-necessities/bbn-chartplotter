/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/scale_visibility.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace chart {

enum class ChartLayer : std::uint8_t {
    coverage, areas, contours, symbols, soundings, coastline,
    basemapWater, basemapLand, basemapInlandWater, basemapCoastline, relief
};
enum class SoundingUnit : std::uint8_t { metres, feet, fathoms, any };
inline constexpr std::array soundingUnits{SoundingUnit::metres, SoundingUnit::feet, SoundingUnit::fathoms};

constexpr unsigned layerBit(ChartLayer layer) { return 1U << static_cast<unsigned>(layer); }
inline constexpr unsigned nauticalChartLayers = layerBit(ChartLayer::coastline) - 1U;
inline constexpr unsigned basemapLayers = layerBit(ChartLayer::relief) - layerBit(ChartLayer::basemapWater);
inline constexpr unsigned allChartLayers = (layerBit(ChartLayer::relief) << 1U) - 1U;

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

constexpr std::string_view depthUnitSuffix(SoundingUnit unit) {
    switch (unit) {
    case SoundingUnit::any:
    case SoundingUnit::metres: return "m";
    case SoundingUnit::feet: return "ft";
    case SoundingUnit::fathoms: return "fm";
    }
    return "m";
}

struct ChartDisplay {
    unsigned layers{allChartLayers};
    SoundingUnit soundingUnit{SoundingUnit::metres};
    VisibilitySettings visibility{};

    // The master switch preserves the user's individual ENC layer choices.
    bool nautical{true};

    [[nodiscard]] constexpr bool showsNautical() const {
        return nautical && (layers & nauticalChartLayers) != 0;
    }

    [[nodiscard]] constexpr bool shows(ChartLayer layer, SoundingUnit unit = SoundingUnit::any) const {
        if (!nautical && (nauticalChartLayers & layerBit(layer))) return false;
        return (layers & layerBit(layer)) != 0 && (unit == SoundingUnit::any || unit == soundingUnit);
    }

    // Precomposed chart images cannot filter individual ENC layers.
    // Terrain, coastline and basemap visibility are independent of this test.
    [[nodiscard]] bool inspecting() const {
        constexpr auto exceptSoundings = nauticalChartLayers & ~layerBit(ChartLayer::soundings);
        return !nautical || (layers & exceptSoundings) != exceptSoundings;
    }

    bool operator==(const ChartDisplay&) const = default;
};

} // namespace chart
