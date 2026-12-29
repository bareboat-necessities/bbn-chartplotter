#include <chart_api/chart/engine.hpp>
#include "weather/internal.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <thread>
using namespace chart_api::chart;
using namespace std::chrono_literals;
namespace {
void expect(bool test, const char* message) {
    if (!test)
        throw std::runtime_error(message);
}
void ok(Result<void> result) {
    if (!result)
        throw std::runtime_error(result.error().message);
}
void near(double a, double b, double epsilon = .01) {
    if (!(std::abs(a - b) < epsilon))
        throw std::runtime_error(std::to_string(a) + " != " + std::to_string(b));
}
void interpolation() {
    forecast::FieldData data;
    data.meta.width = data.meta.height = 2;
    data.meta.field = WeatherField::wind;
    data.grid.lon = 181;
    data.grid.lat = -2;
    data.grid.dx = -2;
    data.grid.dy = 2;
    data.a = {1, 3, 1, 3};
    data.b = {1, -1, 1, -1};
    auto value = data.sample({-1, -180}).value();
    near(value.value, 2);
    near(value.directionTrue.value(), 270);
    near(data.sample({-1, 180})->value, 2);
    expect(!data.sample({1, 180}), "Latitude outside");
    data.a[1] = NAN;
    expect(!data.sample({-1, 180}), "Missing corner");
    expect(data.sample({-2, -179}).has_value(), "Exact sample next to missing");
    data.a = {359, 1, 359, 1};
    data.b.clear();
    data.meta.field = WeatherField::waveDirection;
    near(std::remainder(data.sample({-1, 180})->value, 360), 0);
    data.meta.field = WeatherField::pressure;
    data.a = {1000, 1008, 1000, 1008};
    data.meta.bounds = {-1, -2, 1, 0};
    data.grid.lon = 1;
    forecast::Frame frame{{WeatherField::pressure, std::make_shared<forecast::FieldData>(data)}};
    auto art = forecast::prepare(frame, WeatherField::pressure, true, true, 1, [] { return false; });
    expect(std::holds_alternative<OverlayRaster>(art.front().geometry), "Missing pressure raster");
    expect(std::ranges::any_of(art, [](auto& item) { return item.applicationId == "1004"; }), "Missing isobar");
}
} // namespace
int main(int argc, char** argv) try {
    expect(argc == 2, "Expected fixtures");
    interpolation();
    auto root = std::filesystem::path(argv[1]);
    auto engine = std::move(Engine::create()).value();
    ok(engine->start());
    auto& w = engine->weather();
    int changed = 0;
    auto listener = engine->events().subscribe<WeatherChanged>([&](const auto&) { ++changed; });
    auto open = [&](auto name) {
        ok(w.open(root / name));
        ok(w.wait());
        engine->processEvents();
    };
    open("gfs.grib2");
    auto state = w.state();
    expect(changed && state.inventory->messages.size() == 3 && state.inventory->messages.front().edition == 2,
           "Inventory or events");
    expect(state.valid - state.run.reference == 72h && state.times.size() == 1, "Forecast lead");
    auto values = w.sample({37.5, -125});
    expect(values.size() == 2 && values.front().field == WeatherField::wind, "Missing wind");
    near(values[0].value, std::hypot(3.58, 1.6) * 3600 / 1852);
    near(values[1].value, 1015.44);
    near(w.sample({37.5, 235})[0].value, values[0].value);
    ok(w.setField(WeatherField::pressure));
    ok(w.wait());
    expect(w.state().valid == state.valid, "Field switch changed time");
    w.play();
    expect(!w.state().playing, "Played single frame");
    for (bool users : {false, true})
        for (bool weather : {false, true}) {
            auto& layers = engine->layers();
            ok(users ? layers.show(Layer::userOverlays) : layers.hide(Layer::userOverlays));
            ok(weather ? layers.show(Layer::weather) : layers.hide(Layer::weather));
            expect(layers.status(Layer::weather).effective == weather &&
                       layers.status(Layer::userOverlays).requested == users,
                   "Coupled layer visibility");
        }
    for (double a : {0., .4, 1.}) {
        ok(w.setOpacity(a));
        near(w.state().opacity, a);
    }
    expect(!w.setOpacity(NAN) && !w.setOpacity(1.01) && !w.setPlaybackSpeed(3), "Invalid settings");
    open("waves.grib2");
    expect(w.state().field == WeatherField::waves && w.sample({0, 0}).empty(), "Wave coverage");
    near(w.sample({38, -125}).at(0).value, 1.7);
    ok(w.open(root / "absent"));
    expect(!w.wait() && w.state().field == WeatherField::waves, "Failed replacement lost frame");
    open("steps.grib1");
    auto times = w.state().times;
    expect(times.size() == 3 && times[2] - times[1] == 6h && w.state().inventory->messages.front().edition == 1,
           "GRIB1 times");
    w.first();
    ok(w.wait());
    near(w.sample({50, 5}).at(0).value, 6.85);
    near(w.sample({50, 5}, times.back()).value().at(0).value, 13.85);
    ok(w.seek(times[0] + 2h));
    ok(w.wait());
    expect(w.state().valid == times[1], "Nearest step");
    w.previous();
    ok(w.wait());
    expect(w.state().valid == times[0], "Previous");
    w.next();
    ok(w.wait());
    expect(w.state().valid == times[1], "Next");
    for (int i = 0; i < 100; i++)
        ok(w.seek(times[i % 3]));
    w.last();
    ok(w.wait());
    expect(w.state().valid == times.back(), "Coalesced seeks");
    w.setLoop(true);
    ok(w.setPlaybackSpeed(4));
    w.play();
    std::this_thread::sleep_for(400ms);
    expect(w.state().playing && w.state().cachedBytes < 96 * 1024 * 1024, "Playback");
    ok(engine->layers().hide(Layer::weather));
    expect(!w.state().playing, "Hidden playback");
    w.stop();
    ok(w.wait());
    for (int i = 0; i < 10; i++) {
        ok(w.open(root / "gfs.grib2"));
        w.cancel();
        w.close();
    }
    expect(!w.state().inventory && w.state().cachedBytes == 0, "Close");
    ok(w.open(root / "gfs.grib2"));
    engine->shutdown();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
