#pragma once
#include "display_layers.hpp"
namespace chart::app {
struct BuiltInLayer {
    chart::ChartLayer layer;
    std::string_view option;
    std::string_view label;

    [[nodiscard]] constexpr std::uint64_t id() const { return static_cast<std::uint64_t>(layer); }
};

inline constexpr std::array builtInLayers{
    BuiltInLayer{chart::ChartLayer::relief, "relief", "3D relief"},
    BuiltInLayer{chart::ChartLayer::areas, "areas", "Chart areas"},
    BuiltInLayer{chart::ChartLayer::contours, "contours", "Contours"},
    BuiltInLayer{chart::ChartLayer::symbols, "symbols", "Chart symbols"},
    BuiltInLayer{chart::ChartLayer::soundings, "soundings", "Depth soundings"},
    BuiltInLayer{chart::ChartLayer::coverage, "coverage", "Chart coverage"},
    BuiltInLayer{chart::ChartLayer::coastline, "coastline", "Bundled coastline"},
    BuiltInLayer{chart::ChartLayer::basemapWater, "basemap-water", "Basemap water"},
    BuiltInLayer{chart::ChartLayer::basemapLand, "basemap-land", "Basemap land"},
    BuiltInLayer{chart::ChartLayer::basemapInlandWater, "basemap-inland-water", "Inland water"},
    BuiltInLayer{chart::ChartLayer::basemapCoastline, "basemap-coastline", "Basemap coastline"},
};

} // namespace chart::app
namespace chart_api::chart {
using ::chart::app::BuiltInLayer;
using ::chart::app::builtInLayers;
}
