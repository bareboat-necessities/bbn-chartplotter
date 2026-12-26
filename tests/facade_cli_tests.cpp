#include "facade/processing/commands.hpp"
#include "app/cli/arguments.hpp"
#include "charts/feature_shards.hpp"
#include <bbn/chart/options.hpp>
#include <stdexcept>
#include <vector>

namespace api = bbn::chart;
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
        initial.reliefStyle.depthExaggeration != defaults.terrain.depthExaggeration)
        throw std::runtime_error("CLI and API defaults disagree");
    auto parsed = parseArgs({"chartplotter", "--cache-dir=.", "--packs-only", "--depth-shades", "2", "--size=900x700",
                             "--chart-provider=noaa", "--gpu-cache-mib=80", "--prepare-jobs=3", "--safety-depth=7.5",
                             "--grid=off", "--tilt=80"});
    if (!parsed.sources.offline || !parsed.sources.downloadPortrayal || parsed.packsOffline() ||
        parsed.sources.portrayal.two_shades != true || parsed.width != 900 || parsed.height != 700 ||
        !parsed.sources.enableNoaa || !parsed.sources.providers.empty() || parsed.rendering.cacheMiB != 80 ||
        parsed.preparationJobs != 3 || parsed.sources.portrayal.safety_depth != 7.5 || parsed.showGraticule != false ||
        parsed.tilt != 80)
        throw std::runtime_error("CLI options lost");
    try {
        parseArgs({"chartplotter", "--packs-only", "--offline"});
    } catch (const std::invalid_argument&) {
        return 0;
    }
    throw std::runtime_error("Conflicting network modes accepted");
}
