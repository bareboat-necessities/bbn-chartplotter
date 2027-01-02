#include "scene.hpp"
#include "selection.hpp"
#ifndef CHART_API_CHART_CAMERA_ONLY
#include "downloader/chart_provider.hpp"
#endif
namespace chart_api::chart {
namespace {
constexpr std::array providerNames{"NOAA ENC",         "Local charts", "USACE Inland ENC",
                                   "ELWIS Inland ENC", "EuRIS",        "Brazil raster",
                                   "Peru raster",      "OpenSeaMap",   "CM93"};
bool supported(Layer l) {
#ifndef CHART_API_CHART_CAMERA_ONLY
    if (l == Layer::weather) return true;
#endif
    return l <= Layer::userOverlays || l == Layer::graticuleFrame;
}
} // namespace
LayerStatus Layers::status(Layer l) const {
    if (l >= Layer::count || int(l) < 0)
        return {false, false, VisibilityReason::unsupported};
    const auto state = scene.snapshot();
    auto requested = state.requested[unsigned(l)];
    if (!supported(l))
        return {requested, false, VisibilityReason::unsupported};
    if (!requested)
        return {false, false, VisibilityReason::disabled};
#ifndef CHART_API_CHART_CAMERA_ONLY
    if (l == Layer::weather) {
        const auto weather = scene.weather.state();
        if (!weather.inventory)
            return {true, false, weather.loading ? VisibilityReason::loading :
                weather.diagnostic.empty() ? VisibilityReason::noData : VisibilityReason::failed};
        if (weather.resourceLimited)
            return {true, false, VisibilityReason::resourceLimited};
        return {true, true, VisibilityReason::visible};
    }
#endif
    if (((l <= Layer::soundings || (l >= Layer::rasterCharts && l <= Layer::lights)) &&
         !state.requested[unsigned(Layer::nauticalCharts)]) ||
        (l >= Layer::basemapWater && l <= Layer::basemapCoastline && !state.requested[unsigned(Layer::basemap)]))
        return {true, false, VisibilityReason::parentDisabled};
    if (l == Layer::graticuleFrame && !state.requested[unsigned(Layer::graticule)])
        return {true, false, VisibilityReason::parentDisabled};
    if (l == Layer::underwaterRelief && !state.requested[unsigned(Layer::terrain)])
        return {true, false, VisibilityReason::parentDisabled};
    if ((l == Layer::terrain || l == Layer::underwaterRelief) && !::chart::usesRelief(state.view))
        return {true, false, VisibilityReason::outsideScale};
    if (state.available[unsigned(l)])
        return {true, true, VisibilityReason::visible};
    return {true, false,
            state.limited    ? VisibilityReason::resourceLimited
            : state.loading  ? VisibilityReason::loading
            : state.failed   ? VisibilityReason::failed
            : state.attached ? VisibilityReason::noCoverage
                             : VisibilityReason::noData};
}
Result<void> Layers::change(Layer l, bool visible) {
    if (scene.closed)
        return Error{ErrorCode::invalidState, "Engine stopped"};
    if (int(l) < 0 || !supported(l))
        return Error{ErrorCode::unsupported, "No independent visibility control for this layer"};
    scene.sync();
    if (scene.requested[unsigned(l)] == visible)
        return {};
#ifndef CHART_API_CHART_CAMERA_ONLY
    if (l == Layer::weather) {
        if (!visible) scene.weather.pause();
        scene.requested[unsigned(l)] = visible;
        scene.publishState();
        scene.invalidate();
        scene.bus->publish(LayerChanged{l, visible});
        return {};
    }
#endif
    auto r = scene.options.replace([&](EngineOptions& o) {
        if (l <= Layer::terrain) {
            if (visible)
                o.display.layers |= 1u << unsigned(l);
            else
                o.display.layers &= ~(1u << unsigned(l));
            if (l == Layer::soundings)
                o.display.soundings = visible;
            if (l == Layer::terrain)
                o.terrain.enabled = visible;
        } else if (l == Layer::underwaterRelief)
            o.terrain.showWater = visible;
        else if (l == Layer::nauticalCharts) {
            o.display.nautical = visible;
            if (visible)
                o.basemap.only = false;
        } else if (l == Layer::basemap)
            o.basemap.enabled = visible;
        else if (l == Layer::graticule)
            o.display.graticule = visible;
        else if (l == Layer::graticuleFrame)
            o.display.graticuleFrame = visible;
        else if (l == Layer::nightShadow)
            o.display.nightShadow = visible;
        else if (l == Layer::tides)
            o.hydro.tides = visible;
        else if (l == Layer::currents)
            o.hydro.currents = visible;
    });
    if (!r)
        return r.error();
    scene.sync();
    scene.requested[unsigned(l)] = visible;
    scene.publishState();
    scene.stackChanged = true;
    scene.invalidate();
    scene.bus->publish(LayerChanged{l, visible});
    return {};
}
Result<void> Layers::show(Layer l) {
    return change(l, true);
}
Result<void> Layers::hide(Layer l) {
    return change(l, false);
}
Result<void> Layers::toggle(Layer l) {
    scene.sync();
    return change(l, !status(l).requested);
}
Result<void> Layers::enableProvider(Provider p, bool enabled) {
    if (unsigned(p) >= providerNames.size())
        return Error{ErrorCode::invalidArgument, "Unknown provider"};
    auto r = scene.options.replace([&](EngineOptions& o) {
        auto& charts = o.charts;
        charts.automaticRegionalProviders = false;
        if (!enabled)
            std::erase(charts.providers, p);
        else if (std::ranges::find(charts.providers, p) == charts.providers.end())
            charts.providers.push_back(p);
    });
    if (!r)
        return r.error();
    scene.sync();
    scene.providersChanged = true;
    scene.invalidate();
    return {};
}
std::vector<ProviderInfo> Layers::providers() const {
    auto active = scene.options.get(&EngineOptions::charts).providers;
    std::vector<ProviderInfo> result;
    for (unsigned i = 0; i < providerNames.size(); i++) {
        auto provider = Provider(i);
        auto& info = result.emplace_back(
            ProviderInfo{provider, providerNames[i], std::ranges::find(active, provider) != active.end()});
        info.supported = provider != Provider::euris;
        if (provider == Provider::local)
            info.id = "local";
        else if (provider == Provider::euris)
            info.id = "euris";
#ifndef CHART_API_CHART_CAMERA_ONLY
        else {
            const auto& source = ::chart::chartProvider(static_cast<::chart::ChartProvider>(provider));
            info.id = source.id;
            info.product = source.product;
            info.producer = source.producer;
            info.terms = source.terms;
        }
#endif
    }
    return result;
}
std::vector<ChartEntry> Layers::chartStack() const {
    std::lock_guard lock(scene.snapshotMutex);
    return scene.stack;
}
StackSummary Layers::painted() const {
    // The selection outlives a hidden layer, so that showing it again is immediate.
    if (!scene.snapshot().requested[unsigned(Layer::nauticalCharts)]) return {};
    std::lock_guard lock(scene.snapshotMutex);
    return scene.painted;
}
Result<void> Layers::choose(const std::string& id, bool single, bool hide) {
    auto entry = std::ranges::find(scene.stack, id, &ChartEntry::id);
    if (entry == scene.stack.end() || !entry->available)
        return Error{ErrorCode::unavailable, "Chart unavailable"};
    detail::selectChart(scene, scene.stack, *entry, single, hide);
    if (!hide) {
        if (entry->nativeScale)
            (void)scene.actions.setScale(entry->nativeScale);
        scene.bus->publish(ChartSelected{id});
    }
    {
        std::lock_guard lock(scene.snapshotMutex);
        entry->hidden = hide;
    }
    scene.stackChanged = true;
    scene.invalidate();
    return {};
}
Result<void> Layers::quilt(const std::string& id) {
    return choose(id, false, false);
}
Result<void> Layers::isolate(const std::string& id) {
    return choose(id, true, false);
}
Result<void> Layers::hideChart(const std::string& id) {
    return choose(id, false, true);
}
Result<void> Layers::showChart(const std::string& id) {
    if (scene.closed)
        return Error{ErrorCode::invalidState, "Engine stopped"};
    if (!scene.hidden.erase(id))
        return {};
    {
        std::lock_guard lock(scene.snapshotMutex);
        if (auto entry = std::ranges::find(scene.stack, id, &ChartEntry::id); entry != scene.stack.end())
            entry->hidden = false;
    }
    scene.stackChanged = true;
    scene.invalidate();
    return {};
}
ChartSelection Layers::selection() const {
    return {scene.reference, scene.single, {scene.hidden.begin(), scene.hidden.end()},
            {scene.editions.begin(), scene.editions.end()}};
}
void Layers::restoreAutomaticSelection() {
    scene.reference.clear();
    scene.single = false;
    scene.editions.clear();
    scene.hidden.clear();
    {
        std::lock_guard lock(scene.snapshotMutex);
        for (auto& entry : scene.stack)
            entry.hidden = false;
    }
    scene.stackChanged = true;
    scene.invalidate();
}
} // namespace chart_api::chart
