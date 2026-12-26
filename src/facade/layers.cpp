#include "scene.hpp"
#include "selection.hpp"
namespace bbn::chart {
namespace {
constexpr std::array providerNames{"NOAA ENC",         "Local charts", "USACE Inland ENC",
                                   "ELWIS Inland ENC", "EuRIS",        "Brazil raster",
                                   "Peru raster",      "OpenSeaMap",   "CM93"};
bool supported(Layer l) {
    return l <= Layer::currents || l == Layer::userOverlays || l == Layer::ownship || l == Layer::rangeRings;
}
} // namespace
LayerStatus Layers::status(Layer l) const {
    if (l >= Layer::count || int(l) < 0)
        return {false, false, VisibilityReason::unsupported};
    auto requested = scene.requested[unsigned(l)];
    if (!supported(l))
        return {requested, false, VisibilityReason::unsupported};
    if (!requested)
        return {false, false, VisibilityReason::disabled};
    if (((l <= Layer::soundings || (l >= Layer::rasterCharts && l <= Layer::lights)) &&
         !scene.requested[unsigned(Layer::nauticalCharts)]) ||
        (l >= Layer::basemapWater && l <= Layer::basemapCoastline && !scene.requested[unsigned(Layer::basemap)]))
        return {true, false, VisibilityReason::parentDisabled};
    if (l == Layer::underwaterRelief && !scene.requested[unsigned(Layer::terrain)])
        return {true, false, VisibilityReason::parentDisabled};
    if ((l == Layer::terrain || l == Layer::underwaterRelief) && !::chart::usesRelief(scene.camera.view()))
        return {true, false, VisibilityReason::outsideScale};
    if (scene.available[unsigned(l)])
        return {true, true, VisibilityReason::visible};
    return {true, false,
            scene.limited   ? VisibilityReason::resourceLimited
            : scene.loading ? VisibilityReason::loading
            : scene.failed  ? VisibilityReason::failed
            : scene.surface ? VisibilityReason::noCoverage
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
    auto& active = scene.settings.charts.providers;
    std::vector<ProviderInfo> result;
    for (unsigned i = 0; i < providerNames.size(); i++)
        result.push_back({Provider(i), providerNames[i], std::ranges::find(active, Provider(i)) != active.end()});
    return result;
}
std::vector<ChartEntry> Layers::chartStack() const {
    return scene.stack;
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
    entry->hidden = hide;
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
void Layers::restoreAutomaticSelection() {
    scene.reference.clear();
    scene.single = false;
    scene.editions.clear();
    scene.hidden.clear();
    for (auto& entry : scene.stack)
        entry.hidden = false;
    scene.stackChanged = true;
    scene.invalidate();
}
} // namespace bbn::chart
