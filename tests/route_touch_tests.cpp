#include "../src/ui/route/planner.hpp"
#include <iostream>

namespace {
using namespace chart;
namespace api = chart_api::chart;
struct Surface : api::Presentation {
    OverlayBatch batch;
    api::OverlayBatchResult applyUiBatch(OverlayBatch b) override {
        batch = std::move(b);
        return {};
    }
    api::OverlayBatchResult applyOverlayBatch(OverlayBatch) override { return {}; }
    std::span<const OverlayId> unavailableUi() const override { return {}; }
    void displayLayers(unsigned, bool, api::Units, api::Density, float, float) override {}
    void grid(std::optional<api::Palette>, double) override {}
    void setNightShadow(std::optional<GeoPoint>) override {}
    Point find(std::string name) const {
        for (auto &item : batch.upsert)
            if (auto label = std::get_if<OverlayAnnotation>(&item.geometry); label && label->text == name)
                return label->position;
        throw std::runtime_error("Missing label " + name);
    }
};
void require(bool ok, const char *reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
} // namespace
int main() try {
    require(MeasureTool::pointName(701) == "ZZ" && MeasureTool::pointName(702) == "AAA",
            "Waypoint labels repeated in a long route");
    auto engine = api::Engine::create().value();
    engine->start().value();
    for (auto size : {Point{800, 480}, Point{360, 640}}) {
        Surface surface;
        app::RoutePlanner planner;
        MeasureTool::Frame frame{
            .size = size, .view = {{0, 0}, 10, 0, 0}, .bottom = size.y - 48, .allow = true, .routes = true};
        auto finger = [&](Uint32 kind, Point p, int id = 1, bool busy = false) {
            SDL_Event event{};
            event.type = kind;
            event.tfinger.touchId = 1;
            event.tfinger.fingerId = id;
            event.tfinger.x = float(p.x / size.x);
            event.tfinger.y = float(p.y / size.y);
            if (!planner.handle(*engine, event, size, busy))
                planner.chartTap(event, size, busy);
            planner.layout(surface, frame);
        };
        auto tap = [&](Point p) {
            finger(SDL_FINGERDOWN, p);
            finger(SDL_FINGERUP, p);
        };
        planner.show(*engine);
        planner.layout(surface, frame);
        finger(SDL_FINGERDOWN, {30, 80});
        finger(SDL_FINGERMOTION, {150, 140});
        finger(SDL_FINGERUP, {30, 80});
        finger(SDL_FINGERDOWN, {30, 80});
        finger(SDL_FINGERDOWN, {150, 80}, 2, true);
        finger(SDL_FINGERUP, {150, 80}, 2);
        finger(SDL_FINGERUP, {30, 80});
        require(planner.draft().points.empty(), "Pan or pinch added a point");
        tap({70, 100});
        tap({280, 100});
        require(planner.draft().points.size() == 2, "Tap release lost");
        tap(surface.find("Add"));
        tap({70, 100});
        auto old = planner.draft();
        Point grip{70, 154};
        finger(SDL_FINGERDOWN, grip);
        finger(SDL_FINGERMOTION, {120, 160});
        planner.cancel();
        finger(SDL_FINGERUP, {120, 160});
        require(planner.draft() == old, "Interrupted drag changed draft");
        finger(SDL_FINGERDOWN, grip);
        finger(SDL_FINGERMOTION, {100, 160});
        finger(SDL_FINGERMOTION, {130, 160});
        finger(SDL_FINGERUP, {130, 160});
        require(planner.draft() != old, "Drag lost");
        tap(surface.find("Undo"));
        require(planner.draft() == old, "Drag required multiple undo steps");
        tap({280, 100});
        finger(SDL_FINGERDOWN, {280,154});
        finger(SDL_FINGERMOTION, {230,160});
        planner.edit(*engine, app::RoutePlanner::Edit::removeLast);
        finger(SDL_FINGERUP, {230,160});
        require(planner.draft().points.size()==1 && planner.draft().points.front()==old.points.front(),
                "Drag moved the surviving point after keyboard deletion");
        tap({70,100});
        tap(surface.find("Details"));
        tap(surface.find("Name"));
        for (const char *word : {"Undo", "Apply", "Cancel"}) {
            SDL_Event text{};
            text.type = SDL_TEXTINPUT;
            SDL_strlcpy(text.text.text, word, sizeof text.text.text);
            require(planner.handle(*engine, text, size, false) && planner.typing(), "Text executed a command");
        }
        SDL_Event enter{};
        enter.type = SDL_KEYDOWN;
        enter.key.keysym.sym = SDLK_RETURN;
        planner.handle(*engine, enter, size, false);
        require(planner.draft().points.front().name == "UndoApplyCancel", "Input was not literal");
        MeasureTool ruler;
        ruler.setOpen(true);
        ruler.layout(frame);
        auto drawing = ruler.draw();
        ruler.presented({});
        auto button = ruler.control(MeasureTool::Action::makeRoute);
        require(button.east - button.west >= 48 && button.north - button.south >= 48, "Small Make route control");
        for (auto type : {SDL_FINGERDOWN, SDL_FINGERUP}) {
            SDL_Event event{};
            event.type = type;
            event.tfinger.touchId = 2;
            event.tfinger.x = float(button.center().x / size.x);
            event.tfinger.y = float(button.center().y / size.y);
            require(ruler.handle(event, frame.view), "Ruler leaked tap");
        }
        require(ruler.takeRoute() && !ruler.open(), "Make route lost");
        planner.convert(*engine, ruler.points());
        GeodesicView paths;
        paths.update(frame.view, size);
        const auto &points = planner.draft().points;
        require(paths.route(std::array{points[0].position, points[1].position}) ==
                    std::get<OverlayPaths>(drawing->chart.upsert.front().geometry),
                "Make route changed the ruler path");
        planner.edit(*engine, app::RoutePlanner::Edit::removeLast);
        require(planner.draft().points.size() + 1 == ruler.points().size(), "Edited ruler in place");

        // The shortest path between these equal-latitude points bends well north of the chord.
        const GeoPoint west{-50, 60}, east{50, 60};
        frame.view = {toProjected({0, 60}), 14'000'000 / size.x, 0, 0};
        planner.convert(*engine, std::array{west, east});
        planner.layout(surface, frame);
        const ChartCoordinates camera(frame.view, size, size);
        auto leg = geodesicInverse(west, east);
        auto middle = geodesicDirect(west, leg.initialBearingDegrees, leg.distanceMetres / 2);
        tap({size.x / 2, size.y / 2});
        surface.find("Add"); // The old chord must not select the leg.
        tap(camera.screenAtGeo(middle));
        auto plus = surface.find("+");
        finger(SDL_FINGERDOWN, plus);
        finger(SDL_FINGERMOTION, {plus.x, plus.y + 12});
        require(std::ranges::count_if(surface.batch.upsert, [](const auto &item) {
                    auto path = std::get_if<OverlayScreenPath>(&item.geometry);
                    return path && !path->closed && path->points.size() > 2;
                }) == 2, "Drag preview did not curve both legs");
        planner.cancel();
        planner.layout(surface, frame);
        tap(surface.find("Insert"));
        const auto &edited = planner.draft().points;
        require(edited.size() == 3 && std::abs(edited[1].position.latitude - middle.latitude) < .001,
                "Insert missed the geodesic midpoint");

        // A short Pacific crossing splits at the map edges when centred on Greenwich.
        frame.view = {{0, 0}, worldWidth / size.x, 0, 0};
        planner.convert(*engine, std::array{GeoPoint{170, 0}, GeoPoint{-170, 0}});
        planner.layout(surface, frame);
        tap({size.x / 2, size.y / 2});
        surface.find("Add");
        frame.view.center = toProjected({180, 0});
        frame.view.metersPerPixel /= 10;
        planner.layout(surface, frame);
        tap({size.x / 2, size.y / 2});
        surface.find("Insert");
    }
    engine->shutdown();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
