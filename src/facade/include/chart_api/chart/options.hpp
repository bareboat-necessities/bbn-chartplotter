#pragma once
#include "common.hpp"
#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace chart_api::chart {
enum class Impact { immediate, nextFrame, relayout, reportrayal, reload, repreparation, restartRequired };
enum class DepthShades { two = 2, four = 4 };
enum class Palette { day, dusk, night };
enum class Provider { noaa, local, usace, elwis, euris, brasil, peru, osea, cm93 };
enum class Portrayal { automatic, noaa, native };
enum class Units { metres, feet, fathoms };
enum class Density { standard, overview, full };
enum class RasterScaling { original, smooth, detail };
enum class TerrainMode { automatic, standard, shaded, nautical3d, exploration };
enum class HydroProvider { noaa, canada, xtide, norway };
enum class ReliefProvider {
    mapzen,
    etopo,
    gebco,
    ausBathyTopo,
    noaaCrm,
    pacificBathymetry,
    ibcso,
    ibcao,
    gmrt,
    emodnet,
    chsNonna,
    linzCoastal,
    bluetopo,
    srtm,
    nasadem,
    copernicus90,
    aw3d30,
    copernicus30,
    usgs
};
struct DateRange {
    std::chrono::sys_days first, last;
    bool operator==(const DateRange&) const = default;
};
struct DisplayOptions {
    int width{1280}, height{800}, pickTolerance{5};
    std::optional<double> rotation, tilt, symbolScale;
    unsigned samples{}, layers{2047};
    bool mailbox{}, nautical{true}, soundings{true};
    std::optional<bool> graticule, nightShadow;
    bool graticuleFrame{true}; // The scale frame around the graticule.
    Density declutter{Density::standard};
    float symbolDensity{1}, soundingDensity{1};
    Units soundingUnits{Units::metres};
};
struct PortrayalOptions {
    Portrayal mode{Portrayal::automatic};
    Palette palette{Palette::day};
    DepthShades depthShades{DepthShades::four};
    std::optional<double> safetyDepth, safetyContour, shallowContour, deepContour;
    std::optional<bool> shallowPattern, contourLabels, simplifiedSymbols, plainBoundaries, dataQuality,
        shallowWaterDangers;
    std::optional<DateRange> dateRange;
    unsigned labelScale{100};
    std::string language{"eng"};
};
struct ChartOptions {
    std::optional<GeoBounds> area, view;
    std::vector<Provider> providers{Provider::noaa};
    bool automaticRegionalProviders{true};
    std::vector<std::string> noaaCells, remoteCells;
    std::vector<std::filesystem::path> localInputs;
    RasterScaling rasterScaling{RasterScaling::detail};
};
struct TerrainOptions {
    bool enabled{true}, autoDownload{true}, showLand{true}, showWater{true}, showLabels{true}, showAids{true};
    TerrainMode mode{TerrainMode::automatic};
    std::optional<std::vector<ReliefProvider>> providers;
    double tiltThreshold{60};
    float landExaggeration{2}, depthExaggeration{12}, shadeStrength{1}, lightAzimuth{315}, lightElevation{20},
        opacity{1}, lodErrorPixels{6};
};
struct BasemapOptions {
    bool enabled{true}, autoDownload{true}, only{};
};
struct NetworkOptions {
    bool offline{}, packsOnly{}, refresh{};
    unsigned downloadJobs{4}, prefetchNm{200}, cellAgeHours{}, catalogueAgeHours{};
    bool chartsOffline() const noexcept { return offline || packsOnly; }
};
struct StorageOptions {
    std::filesystem::path cacheDirectory, packDirectory, catalogue, featureDatabase;
    std::filesystem::path navigationDatabase;
    unsigned diskCacheMiB{2048};
    static constexpr unsigned defaultFeatureShards = 4;
};
struct ResourceOptions {
    std::optional<unsigned> preparationJobs;
    unsigned featureWriters{}, chartCacheMiB{}, preparationMiB{}, managedCpuMiB{}, gpuMemoryMiB{}, gpuCacheMiB{128};
};
struct HydroOptions {
    bool tides{true}, currents{true};
    unsigned days{3};
    HydroProvider provider{HydroProvider::noaa};
    std::filesystem::path harmonicsFile;
    std::optional<GeoBounds> region;
};
struct DiagnosticsOptions {
    bool profile{};
};
struct EngineOptions {
    DisplayOptions display;
    PortrayalOptions portrayal;
    ChartOptions charts;
    TerrainOptions terrain;
    BasemapOptions basemap;
    NetworkOptions network;
    StorageOptions storage;
    ResourceOptions resources;
    HydroOptions hydro;
    DiagnosticsOptions diagnostics;
};
using OptionValue = std::variant<std::monostate, bool, double, std::string, std::filesystem::path, GeoBounds, DateRange,
                                 std::vector<Provider>, std::vector<ReliefProvider>, std::vector<std::filesystem::path>,
                                 std::vector<std::string>>;
enum class OptionType { boolean, integer, real, text, path, choice, bounds, dates, list };
struct OptionDescriptor {
    std::string id, category, localizationKey;
    OptionType type;
    OptionValue defaultValue, currentValue;
    std::optional<double> minimum, maximum;
    std::vector<std::string> choices;
    std::string units;
    Impact impact;
    bool available;
    std::vector<std::string> dependencies;
};
struct OptionChange {
    std::string id;
    Impact impact;
};
using Changes = std::vector<OptionChange>;
struct OptionsChanged {
    std::uint64_t revision;
};
class Events;
class Options {
public:
    static EngineOptions defaults() { return {}; }
    static Result<void> validate(const EngineOptions&);
    EngineOptions snapshot() const;
    std::vector<OptionDescriptor> descriptors() const;
    Result<Changes> preview(const EngineOptions&) const;
    Result<Changes> apply(EngineOptions);
    Result<Changes> reset() { return apply(defaults()); }
    template <class T> T get(T EngineOptions::* field) const { return snapshot().*field; }
    template <class T> Result<Changes> set(T EngineOptions::* field, T value) {
        return replace([&](EngineOptions& o) { o.*field = std::move(value); });
    }
    ~Options();

private:
    friend class Engine;
    friend class Layers;
    friend class Actions;
    Options(EngineOptions, Events&);
    Result<Changes> replace(const std::function<void(EngineOptions&)>&);
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace chart_api::chart
