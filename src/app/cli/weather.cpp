#include "weather.hpp"
#include <charconv>
#include <algorithm>
#include <format>
#include <iostream>
#include <cmath>
namespace chart::app {
namespace {
namespace api = chart_api::chart;
void require(api::Result<void> result) {
    if (!result)
        throw std::invalid_argument(result.error().message);
}
api::UtcTime timestamp(std::string_view value) {
    using namespace std::chrono;
    auto digits = [&](int start, int count) {
        int v{};
        auto p = value.data() + start;
        auto [end, error] = std::from_chars(p, p + count, v);
        if (error != std::errc{} || end != p + count || v < 0)
            throw std::invalid_argument("Invalid UTC time");
        return v;
    };
    if (value.size() == 20 && value[4] == '-' && value[7] == '-' && value[10] == 'T' && value[13] == ':' &&
        value[16] == ':' && value[19] == 'Z') {
        auto date = year(digits(0, 4)) / digits(5, 2) / digits(8, 2);
        auto h = digits(11, 2), m = digits(14, 2), s = digits(17, 2);
        if (date.ok() && date.year() >= year(1900) && date.year() <= year(2200) && h < 24 && m < 60 && s < 60)
            return sys_days(date) + hours(h) + minutes(m) + seconds(s);
    }
    throw std::invalid_argument("Expected YYYY-MM-DDTHH:MM:SSZ, first or last");
}
} // namespace
bool WeatherOptions::parse(int& i, int argc, char** argv) {
    std::string_view input(argv[i]);
    auto name = input.substr(0, input.find('='));
    if (name != "--grib" && !name.starts_with("--grib-"))
        return false;
    if (!seen.emplace(name).second)
        throw std::invalid_argument("Duplicate " + std::string(name));
    auto fail = [&] { throw std::invalid_argument("Invalid option or value for " + std::string(name)); };
    if (name == "--grib-info" || name == "--grib-play" || name == "--grib-loop" || name == "--grib-fit") {
        if (name != input)
            fail();
        if (name == "--grib-info")
            info = true;
        if (name == "--grib-play")
            play = true;
        if (name == "--grib-loop")
            loop = true;
        if (name == "--grib-fit")
            fit = true;
        return true;
    }
    if (input == name && ++i >= argc)
        fail();
    std::string_view value = input == name ? argv[i] : input.substr(name.size() + 1);
    if (value.empty())
        fail();
    if (name == "--grib")
        file = std::u8string_view(reinterpret_cast<const char8_t*>(value.data()), value.size());
    else if (name == "--grib-field") {
        for (unsigned j = 0; j <= unsigned(api::WeatherField::currents); ++j)
            if (api::weatherScale(api::WeatherField(j)).name == value)
                field = api::WeatherField(j);
        if (!field)
            fail();
    } else if (name == "--grib-time") {
        if (value == "first")
            first = true;
        else if (value == "last")
            last = true;
        else
            time = timestamp(value);
    } else if (name == "--grib-isobars" || name == "--grib-arrows") {
        if (value != "on" && value != "off")
            fail();
        (name == "--grib-isobars" ? isobars : arrows) = value == "on";
    } else if (name == "--grib-speed" || name == "--grib-opacity") {
        double v{};
        auto end = value.data() + value.size();
        auto result = std::from_chars(value.data(), end, v);
        if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(v))
            fail();
        if (name == "--grib-speed") {
            if (v != .5 && v != 1 && v != 2 && v != 4)
                fail();
            speed = v;
        } else {
            if (v < 0 || v > 1)
                fail();
            opacity = v;
        }
    } else
        fail();
    return true;
}
void WeatherOptions::apply(api::Engine& engine) const {
    if (file.empty())
        return;
    auto& w = engine.weather();
    w.setIsobars(isobars);
    require(w.open(file, field));
    require(w.wait());
    if (time)
        require(w.seek(*time));
    if (first)
        w.first();
    if (last)
        w.last();
    require(w.wait());
    require(w.setOpacity(opacity));
    w.setWindArrows(arrows);
    require(w.setPlaybackSpeed(speed));
    w.setLoop(loop);
    require(engine.layers().show(api::Layer::weather));
    if (fit) {
        auto bounds = w.state().bounds;
        if (bounds.east > 180)
            bounds.east -= 360;
        require(engine.actions().fitBounds(bounds));
    }
    if (play)
        w.play();
}
void WeatherOptions::report() const {
    auto result = api::Weather::inspect(file);
    if (!result)
        throw std::runtime_error(result.error().message);
    const auto& inventory = *result.value();
    if (field && std::ranges::none_of(inventory.messages,
                                      [&](const auto& m) { return m.field == field && m.diagnostic.empty(); }))
        throw std::invalid_argument("Unavailable weather field");
    std::cout << inventory.messages.size() << " fields, " << inventory.runs.size() << " supported runs\n";
    for (auto& m : inventory.messages) {
        auto b = m.bounds;
        std::cout << std::format("GRIB{} {} model={} process={} member={} run={:%FT%R}Z valid={:%FT%R}Z "
                                 "lead={}min {} {} [{}] {} {} {} {} {}x{} bounds={},{},{},{} "
                                 "spacing={},{} grid={} bitmap={} {}\n",
                                 m.edition, m.run.center, m.run.model, m.run.process, m.run.member,
                                 m.run.reference, m.valid,
                                 std::chrono::duration_cast<std::chrono::minutes>(m.valid - m.run.reference).count(),
                                 m.parameter, m.name, m.unit, m.levelType, m.level, m.interval, m.projection,
                                 m.width, m.height, b.west, b.south, b.east, b.north, m.dx, m.dy, m.grid,
                                 m.bitmap, m.diagnostic);
    }
}
} // namespace chart::app
