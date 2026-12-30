#include "bus.hpp"
#include <cmath>
#include <type_traits>
namespace chart_api::chart {
namespace {
template <class T> OptionValue value(const T& v) {
    if constexpr (std::is_same_v<T, bool>)
        return v;
    else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
        return static_cast<double>(v);
    else
        return v;
}
template <class T> OptionValue value(const std::optional<T>& v) {
    return v ? value(*v) : OptionValue{};
}
template <class T> struct Base {
    using Type = T;
};
template <class T> struct Base<std::optional<T>> {
    using Type = T;
};
template <class T> constexpr OptionType kind() {
    if constexpr (std::is_same_v<T, bool>)
        return OptionType::boolean;
    if constexpr (std::is_enum_v<T>)
        return OptionType::choice;
    if constexpr (std::is_integral_v<T>)
        return OptionType::integer;
    if constexpr (std::is_floating_point_v<T>)
        return OptionType::real;
    if constexpr (std::is_same_v<T, std::filesystem::path>)
        return OptionType::path;
    if constexpr (std::is_same_v<T, std::string>)
        return OptionType::text;
    if constexpr (std::is_same_v<T, GeoBounds>)
        return OptionType::bounds;
    if constexpr (std::is_same_v<T, DateRange>)
        return OptionType::dates;
    return OptionType::list;
}

// Keep descriptor metadata, field comparison and numeric validation in one table.
std::vector<OptionDescriptor> describe(const EngineOptions& o) {
    static const EngineOptions defaults{};
    std::vector<OptionDescriptor> out;
    out.reserve(90);
    auto field = [&]<class T>(std::string id, const T& current, const T& initial, Impact impact,
                              std::optional<double> low = {}, std::optional<double> high = {}, std::string units = {},
                              std::vector<std::string> choices = {}, std::vector<std::string> dependencies = {},
                              bool available = true) {
        out.push_back({id, id.substr(0, id.find('.')), "options." + id, kind<typename Base<T>::Type>(), value(initial),
                       value(current), low, high, std::move(choices), std::move(units), impact, available,
                       std::move(dependencies)});
    };
#define OPTION(name, impact, ...) field(#name, o.name, defaults.name, Impact::impact __VA_OPT__(, ) __VA_ARGS__)
    OPTION(display.width, relayout, 160, 16384, "px");
    OPTION(display.height, relayout, 160, 16384, "px");
    OPTION(display.pickTolerance, immediate, 0, 32, "px");
    OPTION(display.rotation, nextFrame, {}, {}, "degrees");
    OPTION(display.tilt, nextFrame, 0, 80, "degrees");
    OPTION(display.symbolScale, relayout, 1, 4);
    OPTION(display.samples, restartRequired, 0, 4, "", {"automatic", "1", "2", "4"});
    OPTION(display.mailbox, restartRequired);
    OPTION(display.layers, nextFrame, 0, 2047);
    OPTION(display.nautical, nextFrame);
    OPTION(display.soundings, nextFrame);
    OPTION(display.graticule, nextFrame);
    OPTION(display.graticuleFrame, nextFrame);
    OPTION(display.nightShadow, nextFrame);
    OPTION(display.declutter, relayout, 0, 2, "", {"standard", "overview", "full"});
    OPTION(display.symbolDensity, relayout, 0.25, 2);
    OPTION(display.soundingDensity, relayout, 0.25, 2);
    OPTION(display.soundingUnits, relayout, 0, 2, "", {"metres", "feet", "fathoms"});
    OPTION(portrayal.mode, reload, 0, 2, "", {"automatic", "noaa", "native"});
    OPTION(portrayal.palette, reportrayal, 0, 2, "", {"day", "dusk", "night"});
    OPTION(portrayal.depthShades, reportrayal, 2, 4, "", {"2", "4"});
    OPTION(portrayal.safetyDepth, reportrayal, 0, 1e8, "m");
    OPTION(portrayal.safetyContour, reportrayal, 0, 1e8, "m");
    OPTION(portrayal.shallowContour, reportrayal, 0, 1e8, "m");
    OPTION(portrayal.deepContour, reportrayal, 0, 1e8, "m");
    OPTION(portrayal.shallowPattern, reportrayal);
    OPTION(portrayal.contourLabels, reportrayal);
    OPTION(portrayal.simplifiedSymbols, reportrayal);
    OPTION(portrayal.plainBoundaries, reportrayal);
    OPTION(portrayal.dataQuality, reportrayal);
    OPTION(portrayal.shallowWaterDangers, reportrayal);
    OPTION(portrayal.dateRange, reportrayal);
    OPTION(portrayal.labelScale, relayout, 0, 100, "%");
    OPTION(portrayal.language, reportrayal);
    OPTION(charts.area, reload);
    OPTION(charts.view, reload);
    OPTION(charts.providers, reload, {}, {}, {},
           {"noaa", "local", "usace", "elwis", "euris", "brasil", "peru", "osea", "cm93"});
    OPTION(charts.automaticRegionalProviders, reload);
    OPTION(charts.noaaCells, reload);
    OPTION(charts.remoteCells, reload);
    OPTION(charts.localInputs, reload);
    OPTION(charts.rasterScaling, repreparation, 0, 2, "", {"original", "smooth", "detail"});
    OPTION(terrain.enabled, reload);
    OPTION(terrain.autoDownload, immediate, {}, {}, {}, {}, {"terrain.enabled", "network.offline", "network.packsOnly"},
           o.terrain.enabled && !o.network.chartsOffline());
    OPTION(terrain.mode, nextFrame, 0, 4, "", {"automatic", "standard", "shaded", "nautical3d", "exploration"});
    OPTION(terrain.providers, reload, {}, {}, {},
           {"mapzen", "etopo", "gebco", "ausBathyTopo", "noaaCrm", "pacificBathymetry", "ibcso", "ibcao", "gmrt",
            "emodnet", "chsNonna", "linzCoastal", "bluetopo", "srtm", "nasadem", "copernicus90", "aw3d30",
            "copernicus30", "usgs"});
    OPTION(terrain.tiltThreshold, nextFrame, 0, std::nextafter(80., 0.), "degrees");
    OPTION(terrain.landExaggeration, nextFrame, 0.1, 50);
    OPTION(terrain.depthExaggeration, nextFrame, 0.1, 50);
    OPTION(terrain.shadeStrength, nextFrame, 0, 2);
    OPTION(terrain.lightAzimuth, nextFrame, 0, 360, "degrees");
    OPTION(terrain.lightElevation, nextFrame, 0, 90, "degrees");
    OPTION(terrain.opacity, nextFrame, 0, 1);
    OPTION(terrain.lodErrorPixels, reload, 1, 24, "px");
    OPTION(terrain.showLand, nextFrame);
    OPTION(terrain.showWater, nextFrame);
    OPTION(terrain.showLabels, nextFrame);
    OPTION(terrain.showAids, nextFrame);
    OPTION(basemap.enabled, reload);
    OPTION(basemap.autoDownload, immediate, {}, {}, {}, {}, {"basemap.enabled", "network.offline", "network.packsOnly"},
           o.basemap.enabled && !o.network.chartsOffline());
    OPTION(basemap.only, reload);
    OPTION(network.offline, immediate);
    OPTION(network.packsOnly, reload);
    OPTION(network.refresh, reload);
    OPTION(network.downloadJobs, restartRequired, 1, 8);
    OPTION(network.prefetchNm, reload, 0, 500, "NM");
    OPTION(network.cellAgeHours, immediate, 0, 8760, "h");
    OPTION(network.catalogueAgeHours, immediate, 0, 8760, "h");
    OPTION(storage.cacheDirectory, restartRequired);
    OPTION(storage.packDirectory, restartRequired);
    OPTION(storage.catalogue, repreparation);
    OPTION(storage.featureDatabase, restartRequired);
    OPTION(storage.navigationDatabase, restartRequired);
    OPTION(storage.diskCacheMiB, immediate, 32, 8192, "MiB");
    OPTION(resources.preparationJobs, restartRequired, 1, 2147483647);
    OPTION(resources.featureWriters, restartRequired, 0, 8);
    OPTION(resources.chartCacheMiB, restartRequired, 8, 2048, "MiB");
    OPTION(resources.preparationMiB, restartRequired, 8, 1024, "MiB");
    OPTION(resources.managedCpuMiB, restartRequired, 32, 3072, "MiB");
    OPTION(resources.gpuMemoryMiB, restartRequired, 24, 3072, "MiB");
    OPTION(resources.gpuCacheMiB, restartRequired, 8, 2048, "MiB");
    OPTION(hydro.tides, nextFrame);
    OPTION(hydro.currents, nextFrame);
    OPTION(hydro.days, reload, 1, 28, "days");
    OPTION(hydro.provider, reload, 0, 3, "", {"noaa", "canada", "xtide", "norway"});
    OPTION(hydro.harmonicsFile, reload);
    OPTION(hydro.region, reload);
    OPTION(diagnostics.profile, immediate);
#undef OPTION
    return out;
}
Changes difference(const EngineOptions& before, const EngineOptions& after) {
    auto old = describe(before);
    auto next = describe(after);
    Changes changes;
    for (std::size_t i = 0; i < old.size(); ++i)
        if (old[i].currentValue != next[i].currentValue)
            changes.push_back({next[i].id, next[i].impact});
    return changes;
}
} // namespace
Result<void> Options::validate(const EngineOptions& o) {
    auto invalid = [](std::string name) { return Error{ErrorCode::invalidArgument, "Invalid " + name}; };
    for (auto& d : describe(o)) {
        if (auto n = std::get_if<double>(&d.currentValue)) {
            if (*n == 0 && d.category == "resources" && d.defaultValue == d.currentValue)
                continue;
            if (!std::isfinite(*n) || (d.minimum && *n < *d.minimum) || (d.maximum && *n > *d.maximum))
                return invalid(d.id);
        }
        if (auto b = std::get_if<GeoBounds>(&d.currentValue)) {
            if (!(b->south >= -90 && b->north <= 90 && b->south < b->north && std::abs(b->east) <= 180 &&
                  std::abs(b->west) <= 180 && b->west != b->east && !(b->west == 180 && b->east == -180)))
                return invalid(d.id);
        }
    }
    if (o.display.samples == 3)
        return invalid("sample count");
    if (o.portrayal.depthShades != DepthShades::two && o.portrayal.depthShades != DepthShades::four)
        return invalid("depth shades");
    if (auto dates = o.portrayal.dateRange; dates && dates->first > dates->last)
        return invalid("date range");
    if (o.network.chartsOffline() && o.network.refresh)
        return invalid("offline refresh");
    if (o.network.offline && o.network.packsOnly)
        return invalid("offline packs-only mode");
    for (auto p : o.charts.providers)
        if (p < Provider::noaa || p > Provider::cm93)
            return invalid("chart provider");
    if (o.terrain.providers)
        for (auto p : *o.terrain.providers)
            if (p < ReliefProvider::mapzen || p > ReliefProvider::usgs)
                return invalid("relief provider");
    return {};
}
struct Options::Impl {
    std::mutex mutex;
    EngineOptions current;
    std::uint64_t revision{};
    std::shared_ptr<Events::Bus> bus;
    Impl(EngineOptions value, Events& events) : current(std::move(value)), bus(events.bus) {}
};
Options::Options(EngineOptions o, Events& events) : impl(std::make_unique<Impl>(std::move(o), events)) {
}
Options::~Options() = default;
EngineOptions Options::snapshot() const {
    std::lock_guard lock(impl->mutex);
    return impl->current;
}
std::vector<OptionDescriptor> Options::descriptors() const {
    return describe(snapshot());
}
Result<Changes> Options::preview(const EngineOptions& o) const {
    if (auto r = validate(o); !r)
        return r.error();
    return difference(snapshot(), o);
}
Result<Changes> Options::apply(EngineOptions next) {
    return replace([&](EngineOptions& o) { o = std::move(next); });
}
Result<Changes> Options::replace(const std::function<void(EngineOptions&)>& edit) {
    std::unique_lock lock(impl->mutex);
    auto next = impl->current;
    edit(next);
    if (auto r = validate(next); !r)
        return r.error();
    auto changes = difference(impl->current, next);
    // close() and the actual commit must be ordered, even if validation
    // overlaps shutdown. Release both locks before signalling the host.
    std::unique_lock gate(impl->bus->mutex);
    if (impl->bus->closed)
        return Error{ErrorCode::invalidState, "Engine stopped"};
    if (!changes.empty()) {
        impl->current = std::move(next);
        auto revision = ++impl->revision;
        gate.unlock();
        lock.unlock();
        impl->bus->publish(OptionsChanged{revision});
    }
    return changes;
}
} // namespace chart_api::chart
