#include <SDL.h>
#include <bbn/chart/adapters/sdl.hpp>
#include <bbn/chart/chartplotter.hpp>
#include <ogr_geometry.h>
#include <iostream>

using namespace bbn::chart;
template <class T> void checked(Result<T> result) {
    if (!result)
        throw std::runtime_error(result.error().message);
}
int main(int argc, char **argv) try {
    if (argc != 3)
        throw std::invalid_argument("Expected fixture cache directory and output PNG");
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO))
        throw std::runtime_error(SDL_GetError());
    struct Cleanup {
        ~Cleanup() { SDL_Quit(); }
    } cleanup;
    EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = argv[1];
    auto e = Engine::create(options).value();
    auto &renderer = e->rendering();
    checked(renderer.attach(sdl::offscreenTarget(1200, 700)));
    checked(e->start());
    checked(renderer.update());
    GeoBounds bounds{-.013, -.006, .013, .006};
    checked(e->actions().fitBounds(bounds));
    RoutingRequest request;
    request.start = {0, -.01};
    request.destination = {0, .01};
    request.vessel = {.lengthMeters = 10,
                      .beamMeters = 3,
                      .draftMeters = 2,
                      .airDraftMeters = 14,
                      .minimumUnderKeelClearanceMeters = .5,
                      .minimumLateralClearanceMeters = 35};
    request.alternatives = 2;
    auto result = e->routing().calculate(request).waitForResult().value();
    if (!result->hasValidatedRoute() || result->candidates.size() != 2)
        throw std::runtime_error("No route");
    OverlayBatch batch;
    auto add = [&](OverlayGeometry geometry, OverlayStyle style) {
        auto id = batch.upsert.size() + 1;
        batch.upsert.push_back({id, std::move(geometry), style, {.zOrder = static_cast<int>(id)}});
    };
    auto data = e->queries().routingEvidence(bounds).value();
    for (auto &f : data.features) {
        if (f.id.type != "LNDARE")
            continue;
        OGRGeometry *raw{};
        if (OGRGeometryFactory::createFromWkb(f.geometryWkb.data(), nullptr, &raw, f.geometryWkb.size(),
                                              wkbVariantIso) != OGRERR_NONE)
            return 2;
        std::unique_ptr<OGRGeometry> shape(raw);
        OverlayPolygon polygon;
        auto &ring = polygon.rings.emplace_back();
        if (wkbFlatten(raw->getGeometryType()) != wkbPolygon || raw->IsEmpty())
            return 2;
        auto outline = raw->toPolygon()->getExteriorRing();
        for (int i = 0; i < outline->getNumPoints(); ++i)
            ring.push_back({outline->getX(i), outline->getY(i)});
        add(polygon, {0xff635c42U, 0xffb6def0U, 2, 10});
    }
    for (size_t i = 0; i < result->candidates.size(); ++i) {
        OverlayPolyline line;
        for (auto p : result->candidates[i].waypoints)
            line.points.push_back({p.longitude, p.latitude});
        auto color = i ? 0xff996920U : 0xff9925a4U;
        add(line, {color, 0, 4, 12});
        for (auto p : line.points)
            add(OverlaySymbol{p, 0, OverlayGlyph::diamond}, {color, 0xffffffffU, 2, 12});
    }
    add(OverlayAnnotation{{36, 50},
                          "BBN    /    Synthetic island passage     •     2 alternatives     •     35 m lateral margin",
                          true,
                          1120},
        {0xff281909U, 0xffffffffU, 1, 21});
    for (auto [x, label] : {std::pair{-.01, "Departure"}, std::pair{.01, "Destination"}, std::pair{0., "Island"}})
        add(OverlayText{{x, 0}, label, {0, -25}}, {0xff281909U, 0xffffffffU, 1, 15});
    if (!e->overlays().apply(std::move(batch)).value().rejected.empty())
        return 3;
    checked(renderer.update());
    checked(renderer.renderFrame());
    checked(renderer.snapshot(argv[2]));
    e->shutdown();
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
