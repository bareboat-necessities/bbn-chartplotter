#include "app/cli/arguments.hpp"
#include "charts/feature_shards.hpp"
#include "facade/processing/commands.hpp"
#include "facade/runtime.hpp"
#include "relief/relief_loader.hpp"
#include <chart_api/chart/adapters/session.hpp>
#include <chart_api/chart/options.hpp>
#include <stdexcept>
#include <vector>

namespace api = chart_api::chart;
static_assert(api::StorageOptions::defaultFeatureShards == chart::nativeFeatureShards);
static_assert(chart::allChartLayers == 2047);
chart::app::Options parseArgs(std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& arg : args)
        argv.push_back(arg.data());
    return chart::app::cli::resolve(chart::app::cli::parse(static_cast<int>(args.size()), argv.data()));
}
int main() {
    const auto defaults = api::Options::defaults();
    auto initial = parseArgs({"chartplotter", "--cache-dir", "."});
    if (initial.width != defaults.display.width || initial.height != defaults.display.height ||
        initial.diskCacheMiB != defaults.storage.diskCacheMiB ||
        initial.sources.downloadJobs != defaults.network.downloadJobs ||
        initial.sources.portrayal.two_shades.value_or(false) || initial.display.layers != defaults.display.layers ||
        initial.reliefStyle.depthExaggeration != defaults.terrain.depthExaggeration || !initial.showGraticuleFrame ||
        !defaults.display.graticuleFrame)
        throw std::runtime_error("CLI and API defaults disagree");
    auto parsed = parseArgs({"chartplotter", "--cache-dir=.", "--packs-only", "--depth-shades", "2", "--size=900x700",
                             "--chart-provider=noaa", "--gpu-cache-mib=80", "--prepare-jobs=3", "--safety-depth=7.5",
                             "--grid=off", "--grid-frame=off", "--tilt=80"});
    if (!parsed.sources.portrayalOffline() || parsed.packsOffline())
        throw std::runtime_error("Packs-only must keep portrayal offline and permit explicit pack requests");
    if (parsed.sources.portrayal.two_shades != true || parsed.width != 900 || parsed.height != 700 ||
        !parsed.sources.enableNoaa || !parsed.sources.providers.empty() || parsed.rendering.cacheMiB != 80 ||
        parsed.preparationJobs != 3 || parsed.sources.portrayal.safety_depth != 7.5 || parsed.showGraticule != false ||
        parsed.showGraticuleFrame || parsed.tilt != 80)
        throw std::runtime_error("CLI options lost");
    api::EngineOptions custom;
    custom.network.offline = true;
    custom.storage.cacheDirectory = ".";
    custom.hydro.provider = api::HydroProvider::norway;
    custom.hydro.tides = false;
    custom.hydro.currents = false;
    custom.hydro.days = 5;
    custom.terrain.showWater = false;
    auto plan = api::sdl::plan(custom);
    if (plan.settings.hydroProvider != chart::hydro::Provider::norway || !plan.settings.noTides ||
        !plan.settings.noCurrents || plan.settings.hydroDays != 5 || plan.settings.reliefStyle.showWater)
        throw std::runtime_error("Session lost hydrographic or relief settings");
    using chart::app::SessionPurpose;
    auto cached = chart::app::sessionOptions(custom, {}, SessionPurpose::cachedRelief);
    if (cached.reliefProviders != chart::allCachedReliefProviders || !cached.prepareCachedRelief)
        throw std::runtime_error("Untargeted cached preparation omitted providers");
    auto offline = parseArgs({"chartplotter", "--cache-dir=.", "--offline", "--prepare-relief"});
    if (!offline.sources.portrayalOffline() || !offline.packsOffline())
        throw std::runtime_error("Offline must disable both portrayal and pack downloads");
    if (!offline.prepareCachedRelief || offline.reliefProviders != cached.reliefProviders)
        throw std::runtime_error("Implicit offline relief selection differs from cached preparation");
    custom.terrain.providers = std::vector{api::ReliefProvider::etopo};
    auto targeted = chart::app::sessionOptions(custom, {}, SessionPurpose::cachedRelief);
    if (std::ranges::count(targeted.reliefProviders, true) != 1 ||
        !targeted.reliefProviders[unsigned(chart::ReliefProvider::etopo)])
        throw std::runtime_error("Explicit relief selection ignored");
    try {
        parseArgs({"chartplotter", "--packs-only", "--offline"});
    } catch (const std::invalid_argument&) {
        return 0;
    }
    throw std::runtime_error("Conflicting network modes accepted");
}
