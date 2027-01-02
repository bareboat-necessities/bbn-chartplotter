#include <algorithm>
#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace chart_api::chart;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
int main() {
    auto engine = Engine::create().value();
    CHECK(engine->start());
    auto& r = engine->rendering();
    auto& a = engine->actions();
    auto& l = engine->layers();
    int changes{};
    auto subscription = engine->events().subscribe<ViewChanged>([&](auto&) { ++changes; });
    CHECK(r.resize({{900, 600}, {1800, 1200}}));
    CHECK(r.setViewport({100, 50, 600, 400}));
    CHECK(!r.setViewport({800, 0, 400, 300}));
    CHECK(a.centerOn({40.6892, -74.0445}));
    CHECK(a.setScale(25000));
    a.setRotation(35);
    a.setTilt(55);
    auto center = r.geoToScreen({40.6892, -74.0445});
    CHECK(std::hypot(center.x - 400, center.y - 250) < 1e-6);
    auto pos = r.screenToGeo({367, 288});
    auto px = r.geoToScreen(pos, PixelSpace::framebuffer);
    CHECK(std::hypot(px.x - 734, px.y - 576) < 1e-5);
    auto before = r.metersPerPixel();
    a.zoomAt({367, 288}, 2);
    CHECK(r.metersPerPixel() < before);
    auto after = r.geoToScreen(pos);
    CHECK(std::hypot(after.x - 367, after.y - 288) < 1e-5);
    auto saved = a.view();
    a.panByPixels({40, 50});
    CHECK(a.previousView() && a.view() == saved);
    CHECK(a.nextView() && a.view() != saved);
    CHECK(a.registry().size() == unsigned(ActionId::count));
    CHECK(!a.state(ActionId::fitWeather).enabled && !a.execute(ActionId::fitWeather));
    CHECK(a.state(ActionId::fitWeather).available == engine->capabilities().weather);
#ifdef CHART_API_CHART_CAMERA_ONLY
    CHECK(a.fitWeather().error().code == ErrorCode::unsupported);
    CHECK(l.status(Layer::weather).reason == VisibilityReason::unsupported);
#else
    CHECK(a.fitWeather().error().code == ErrorCode::unavailable);
#endif
    CHECK(a.state(ActionId::setScale).parameter == Parameter::denominator);
    CHECK(!a.execute(ActionId::setScale, Pixel{20, 20}));
    CHECK(a.execute(ActionId::setScale, 25000.));
    CHECK(a.execute(ActionId::centerOn, GeoPosition{42, -70}));
    CHECK(a.panByDegrees(1, -1));
    CHECK(std::abs(r.screenToGeo({400, 250}).latitude - 43) < 1e-5);
    CHECK(a.execute(ActionId::northUp));
    CHECK(a.state(ActionId::northUp).checked);
    CHECK(!a.centerOn({95, 1}));
    CHECK(a.fitBounds({179, 5, -179, 7}));
    CHECK(std::abs(r.screenToGeo({400, 250}).longitude) > 179.99);
    CHECK(a.transitionTo({40, -80}, std::chrono::seconds(1)));
    CHECK(a.execute(ActionId::cancelTransition));
    std::vector<Layer> notified;
    auto layerEvents = engine->events().subscribe<LayerChanged>([&](auto& e) { notified.push_back(e.layer); });
    CHECK(l.hide(Layer::nauticalCharts));
    CHECK(l.status(Layer::soundings).reason == VisibilityReason::parentDisabled);
    CHECK(l.hide(Layer::soundings));
    CHECK(l.status(Layer::soundings).reason == VisibilityReason::disabled);
    CHECK(l.enableProvider(Provider::osea));
    CHECK(l.providers().at(unsigned(Provider::osea)).enabled);
    CHECK(!l.isolate("unknown"));
    CHECK(l.showChart("unknown"));
    CHECK(l.selection().automatic());
    CHECK(!r.renderFrame());
    CHECK(!r.needsFrame());
    engine->processEvents();
    CHECK(changes == 1);
    CHECK((notified == std::vector{Layer::nauticalCharts, Layer::soundings}));
    auto style = a.view().relief;
    style.depthExaggeration = 9;
    a.setReliefStyle(style);
    CHECK(l.hide(Layer::graticule));
    CHECK(l.status(Layer::graticuleFrame).reason == VisibilityReason::parentDisabled);
    CHECK(l.hide(Layer::graticuleFrame));
    CHECK(!engine->options().snapshot().display.graticuleFrame);
    CHECK(!l.status(Layer::graticule).requested);
    CHECK(a.view().relief.depthExaggeration == 9);
    a.setReliefEnabled(false);
    CHECK(l.show(Layer::graticule));
    CHECK(l.status(Layer::graticuleFrame).reason == VisibilityReason::disabled);
    CHECK(l.toggle(Layer::graticuleFrame));
    CHECK(engine->options().snapshot().display.graticuleFrame);
    engine->processEvents();
    CHECK(std::ranges::count(notified, Layer::graticuleFrame) == 1);
    auto display = engine->options().snapshot().display;
    display.graticuleFrame = false;
    CHECK(engine->options().set(&EngineOptions::display, display));
    CHECK(r.update());
    CHECK(!l.status(Layer::graticuleFrame).requested && l.status(Layer::graticule).requested);
    CHECK(!engine->options().snapshot().terrain.enabled);
    CHECK(l.show(Layer::soundings));
    auto config = engine->options().snapshot();
    config.display.soundings = false;
    CHECK(engine->options().apply(config));
    CHECK(l.toggle(Layer::soundings));
    CHECK(l.status(Layer::soundings).requested);
    CHECK(engine->options().snapshot().display.soundings);
#ifndef CHART_API_CHART_CAMERA_ONLY
    auto providers = l.providers();
    CHECK(std::ranges::find(providers, "noaa", &ProviderInfo::id) != providers.end());
    GeoPosition path[]{{0, 179}, {0, -179}, {0, -178}};
    auto measurement = measure(path).value();
    CHECK(measurement.legs.size() == 2);
    CHECK(std::abs(measurement.totalMetres - 333958.47) < 0.01);
    auto end = destination(path[0], 90, measurement.totalMetres).value();
    CHECK(std::abs(end.longitude + 178) < 1e-6);
    CHECK(!measureLeg(path[0], {91, 0}));
#endif
    std::jthread reader([&] {
        for (int i = 0; i < 500; ++i) {
            auto view = a.view();
            CHECK(std::isfinite(view.metersPerPixel) && view.metersPerPixel > 0);
            CHECK(a.viewport().x > 0);
            CHECK(std::isfinite(r.screenToGeo({400, 250}).latitude));
            CHECK(std::isfinite(r.geoToScreen({40, -74}).x));
            CHECK(l.chartStack().empty());
            CHECK(l.painted().charts.empty());
            CHECK(!l.status(Layer::soundings).effective);
            CHECK(!r.statistics().presented);
        }
    });
    for (int i = 0; i < 500; ++i) {
        a.panByPixels({1, 1});
        CHECK(l.toggle(Layer::soundings));
    }
}
