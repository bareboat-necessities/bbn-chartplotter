#pragma once
#include "options.hpp"
#include "sources.hpp"
#include "touch_mode.hpp"

namespace chart::app {
enum class Portrayal { noaa, native };

enum class ReliefCommand { providers, providerInfo, world, importWorld, radius, bbox, status, verify, prune };

struct RadiusSelection {
    Point center; // Longitude and latitude in degrees.
    chart::ChartArea bounds;
    double nauticalMiles;
};

double depth(std::string_view input, std::string_view option);
} // namespace chart::app
namespace chart_api::chart {
using ::chart::app::RadiusSelection;
using ::chart::app::ReliefCommand;
using ::chart::app::TouchMode;
struct BatchOptions {
    std::optional<::chart::ChartArea> reliefRadiusArea;
    std::vector<std::pair<::chart::ChartProvider, ::chart::OseaRegion>> downloadProviders;
    std::optional<RadiusSelection> downloadRadius;
    std::optional<ReliefCommand> reliefCommand;
    std::optional<::chart::WorldReliefResolution> worldResolution;
    std::optional<::chart::ReliefProvider> reliefProviderInfo;
    std::optional<RadiusSelection> reliefDownloadRadius;
    std::optional<chart::Bounds> reliefDownloadBbox;
    std::filesystem::path worldReliefImport;
    std::filesystem::path snapshot;
    std::filesystem::path brazilRasterDirectory;
    std::filesystem::path cm93Directory;
    bool cm93Offsets{};
    std::filesystem::path basemapImport;
    std::optional<::chart::BasemapResolution> basemapInstall;
    int frames{};
    bool prepareOnly{};
    bool prepareCached{};
    std::filesystem::path prepareCellList;
    bool prepareCachedRelief{};
    bool prepareBasemap{};
    bool basemapStatus{};
    bool wrapBasemapAntimeridian{};
    bool prepareRelief{};
    bool prepareCatalogue{};
    bool downloadBrazilRasterSnapshot{};
    bool listChartProviders{};
    bool pruneCache{};
    bool touchCrosshair{};
    TouchMode touchMode{TouchMode::automatic};
    std::optional<double> uiScale; // Automatic when empty.
    std::optional<double> magnify, buttonScale;
    bool overlayDemo{};
    bool overlayBenchmark{};
    bool help{};
    bool hydroTides{}, hydroCurrents{}, noTides{}, noCurrents{};
    bool explicitSize{};
    bool isolatedLayer{}; // --layer names anything but all.
};
struct JobRequest : BatchOptions {
    EngineOptions configuration;
    bool explicitShades{}, explicitProviders{}, explicitCatalogueAge{}, nativeOptions{};
};
} // namespace chart_api::chart
