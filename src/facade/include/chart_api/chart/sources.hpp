#pragma once
#include "chart_stack.hpp"
#include <chrono>
#include <filesystem>
namespace chart {
// Longitude and latitude in degrees. West greater than east crosses the antimeridian.
struct ChartArea {
    double west;
    double south;
    double east;
    double north;

    bool operator==(const ChartArea&) const = default;
};

enum class OseaRegion { europe, australia, japan };
inline constexpr std::array oseaRegions{OseaRegion::europe, OseaRegion::australia, OseaRegion::japan};

enum class BasemapResolution : unsigned char { low, medium, high, full };
enum class WorldReliefResolution { coarse, medium, full };
// Low-to-high source precedence within each material. ENC depth and land/water
// masks are assembled separately and retain precedence over regional rasters.
enum class ReliefProvider {
    mapzen, etopo, gebco, ausBathyTopo, noaaCrm, pacificBathymetry, ibcso, ibcao, gmrt, emodnet, chsNonna, linzCoastal, bluetopo,
    srtm, nasadem, copernicus90, aw3d30, copernicus30, usgs, count
};

inline constexpr auto reliefProviderCount = static_cast<std::size_t>(ReliefProvider::count);
using ReliefProviderSelection = std::array<bool, reliefProviderCount>;


ChartArea parseNoaaArea(std::string_view coordinates, std::string_view option = "--area");
WorldReliefResolution parseWorldReliefResolution(std::string_view);
std::optional<BasemapResolution> parseBasemapResolution(std::string_view);
std::optional<ReliefProvider> findReliefProvider(std::string_view);
ReliefProviderSelection parseReliefProviders(std::string_view);
std::optional<ChartProvider> chartProviderById(std::string_view);
std::string_view s101Language(std::string_view);
std::optional<std::chrono::sys_days> parse_portrayal_date(std::string_view);
std::filesystem::path defaultCacheDirectory();
}
