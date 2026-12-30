#include "facade/scene.hpp"
#include "weather/internal.hpp"
#include "weather/overlay_ids.hpp"
#include <algorithm>
#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/engine.hpp>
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
struct AdmissionSurface final : detail::Surface {
    bool accept{};
    unsigned attempts{}, removed{}, resident{};
    OverlayBatchResult apply(detail::Scene&, OverlayBatch batch) override {
        OverlayBatchResult result;
        for (auto& item : batch.upsert) {
            if (!forecast::weatherId(item.id))
                continue;
            ++attempts;
            if (!accept)
                result.rejected.push_back(item.id);
            else
                ++resident;
        }
        for (auto id : batch.remove)
            removed += forecast::weatherId(id);
        return result;
    }
    std::shared_ptr<::chart::WorkerPool> inspectionPool() override {
        return {};
    }
    std::shared_ptr<::chart::ResourceManager> inspectionBudget() override {
        return {};
    }
    Presentation& presentation() override {
        throw std::runtime_error("Unexpected UI");
    }
    SurfaceSize size() const override {
        return {{640, 480}, {640, 480}};
    }
    void resize() override {}
    void update(detail::Scene&) override {}
    std::vector<OverlayHit> pick(Point, double) override {
        return {};
    }
#ifdef CHART_API_CHART_QUERIES
    PickResult features(Point, double) override {
        return {};
    }
#endif
    bool present(detail::Scene&, Image*) override {
        return true;
    }
    void save(const std::filesystem::path&, Image) override {}
    std::string name() const override {
        return "admission test";
    }
};
struct AdmissionTarget final : detail::Target {
    AdmissionSurface* surface{};
    std::unique_ptr<detail::Surface> open(detail::Scene&) override {
        auto owned = std::make_unique<AdmissionSurface>();
        surface = owned.get();
        return owned;
    }
};
void retryRejected(const std::filesystem::path& file) {
    auto engine = std::move(Engine::create()).value();
    auto& rendering = engine->rendering();
    auto target = std::make_shared<AdmissionTarget>();
    ok(rendering.attach(RenderTarget(target)));
    ok(engine->start());
    auto& weather = engine->weather();
    ok(weather.open(file));
    ok(weather.wait());
    engine->processEvents();
    bool wake = false;
    auto listener = engine->events().subscribe<WeatherChanged>(
        [&](const WeatherChanged& e) { wake |= e.kind == WeatherChanged::display; });
    auto& surface = *target->surface;
    expect(rendering.renderFrame().value(), "Render initial weather");
    expect(weather.state().resourceLimited && surface.attempts && surface.removed == surface.attempts,
           "Rejected weather not withdrawn");
    surface.accept = true;
    auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!wake && std::chrono::steady_clock::now() < deadline) {
        engine->processEvents();
        std::this_thread::sleep_for(10ms);
    }
    expect(wake && rendering.renderFrame().value(), "No admission retry wakeup");
    expect(!weather.state().resourceLimited && surface.resident, "Stationary weather did not recover");
    engine->shutdown();
}
void vectorGroups() {
    forecast::Source source;
    WeatherMessage m;
    m.field = WeatherField::wind;
    m.parameter = "10u";
    m.grid = "global";
    auto add = [&](WeatherMessage next, bool second) {
        source.info->messages.push_back(next);
        source.records.emplace_back().second = second;
    };
    add(m, false);
    m.parameter = "10v";
    auto different = m;
    different.run.member = "3";
    add(different, true);
    different = m;
    different.grid = "regional";
    add(different, true);
    different = m;
    different.run.reference += 6h;
    add(different, true);
    different = m;
    different.interval = "avg 0-3 h";
    add(different, true);
    different = m;
    different.level = "100";
    add(different, true);
    forecast::index(source);
    expect(source.catalogue.empty(), "Unrelated vector components were paired");
    add(m, true);
    forecast::index(source);
    expect(source.catalogue.at(m.run).at(WeatherField::wind).at(m.valid).second == 6, "Vector pairing");
    forecast::Record r;
    m = {};
    m.parameter = "sp";
    m.unit = "Pa";
    m.interval = "instant 0 h";
    m.levelType = "surface";
    forecast::identify(m, r);
    expect(!m.field, "Surface pressure is not sea level pressure");
    m.parameter = "tp";
    m.unit = "m";
    m.interval = "accum 0-3 h";
    forecast::identify(m, r);
    expect(m.field == WeatherField::precipitation, "Rain accumulation");
    near(r.factor, 1000);
    m.parameter = "prate";
    m.unit = "kg m**-2 s**-1";
    m.interval = "avg 0-3 h";
    forecast::identify(m, r);
    expect(m.field == WeatherField::rainRate, "Rain rate");
    near(r.factor, 3600);
}
void arrows() {
    auto data = std::make_shared<forecast::FieldData>();
    data->meta.width = data->meta.height = 2;
    data->meta.field = WeatherField::wind;
    data->grid.lon = -10;
    data->grid.lat = 10;
    data->grid.dx = 20;
    data->grid.dy = -20;
    data->a.assign(4, 12);
    data->b.assign(4, 0);
    WeatherState state;
    forecast::Frame frame{{state.field, data}};
    for (double rotation : {0., 55.}) {
        View view{{0, 0}, 500, rotation, rotation};
        forecast::Art art;
        forecast::symbols(art, {}, frame, state, view, {800, 480}, 1);
        expect(!art.empty() && art.size() < 100, "Wind density");
        for (auto& item : art) {
            expect(!item.policy.pickable && item.policy.depth == OverlayDepth::seaLevel, "Picking or draping");
            auto& arrow = std::get<OverlaySymbol>(item.geometry);
            near(std::fmod(arrow.bearingDegrees, 360.), 90);
        }
    }
    data->meta.field = WeatherField::currents;
    near(data->sample({0, 0})->directionTrue.value(), 90);
    data->a.assign(4, 0);
    expect(!data->sample({0, 0})->directionTrue, "Calm current has direction");
    expect(weatherColor(WeatherField::wind, 5, .4) != weatherColor(WeatherField::wind, 5, 1), "Night colors");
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
    // A large number of level crossings must not discard a forecast.
    data.meta.width = data.meta.height = 121;
    data.grid.dx = -2. / 120;
    data.grid.dy = 2. / 120;
    data.a.resize(121 * 121);
    for (int row = 0; row < 121; ++row)
        for (int col = 0; col < 121; ++col)
            data.a[row * 121 + col] = 980 + ((row + col) % 2) * 40 + col * .1;
    frame[WeatherField::pressure] = std::make_shared<forecast::FieldData>(data);
    auto dense = forecast::prepare(frame, WeatherField::pressure, true, false, 1, [] { return false; });
    std::size_t count{};
    for (const auto& item : dense)
        count += std::get<OverlayPaths>(item.geometry).paths.size();
    expect(count > 0 && count <= 50000, "Bounded isobar resolution");
}
} // namespace
int main(int argc, char** argv) try {
    expect(argc == 2, "Expected fixtures");
    vectorGroups();
    arrows();
    interpolation();
    auto root = std::filesystem::path(argv[1]);
    retryRejected(root / "gfs.grib2");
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
    auto& actions = engine->actions();
    expect(actions.state(ActionId::fitWeather).enabled, "Missing forecast fit action");
    ok(actions.execute(ActionId::fitWeather));
    auto fitted = actions.view();
    ok(actions.fitBounds(state.bounds));
    expect(actions.view() == fitted, "Wrong forecast fit");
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
    open("eta.grib2");
    auto projected = w.state().inventory->messages.front();
    expect(projected.gridRelative && projected.projection == "lambert", "Lambert metadata");
    auto wind = w.sample({12.19, -133.459}).at(0);
    near(wind.value, 9 * 3600. / 1852);
    near(wind.directionTrue.value(), 73.74652);
    near(w.sample({38, -125}).at(0).value, 5.76285);
    open("polar-lambert.grib2");
    auto polar = w.state().bounds;
    expect(polar.north == 90 && polar.west == -180 && polar.east == 180, "Interior Lambert pole");
    expect(!w.sample({85, -95}).empty(), "Missing projected high-latitude sample");
    expect(!w.sample({90, -95}).at(0).directionTrue, "Undefined pole direction");
    open("waves.grib2");
    expect(w.state().field == WeatherField::waves && w.sample({0, 0}).empty(), "Wave coverage");
    near(w.sample({38, -125}).at(0).value, 1.7);
    auto wave = w.state().inventory->messages.front();
    expect(wave.bitmap && wave.missingCount == 25350 && w.sample({38, -121}).empty(), "Wave land mask");
    ok(w.open(root / "waves.grib2", WeatherField::wind));
    expect(!w.wait() && w.state().field == WeatherField::waves, "Unavailable field lost previous file");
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
    auto until = std::chrono::steady_clock::now() + 5s;
    bool advanced = false, wrapped = false;
    while (!wrapped && std::chrono::steady_clock::now() < until) {
        auto now = w.state().valid;
        advanced |= now == times[1];
        wrapped = advanced && now == times[0];
        std::this_thread::sleep_for(10ms);
    }
    expect(wrapped, "Playback did not wrap");
    w.pause();
    ok(w.wait());
    auto paused = w.state().valid;
    std::this_thread::sleep_for(300ms);
    expect(w.state().valid == paused, "Advanced while paused");
    w.play();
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
