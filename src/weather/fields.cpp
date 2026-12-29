#include "internal.hpp"
#include <proj.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <tuple>

namespace chart_api::chart {
using forecast::Field;
const WeatherScale& weatherScale(Field field) {
    static constexpr WeatherScale scales[]{{Field::wind, "wind", "kn", 0, 60},
                                           {Field::gusts, "gusts", "kn", 0, 60},
                                           {Field::pressure, "pressure", "hPa", 970, 1040},
                                           {Field::waves, "waves", "m", 0, 10},
                                           {Field::wavePeriod, "wave-period", "s", 0, 20},
                                           {Field::waveDirection, "wave-direction", "°T", 0, 360},
                                           {Field::precipitation, "precipitation", "mm", 0, 50},
                                           {Field::rainRate, "rain-rate", "mm/h", 0, 20},
                                           {Field::temperature, "temperature", "°C", -20, 40},
                                           {Field::seaTemperature, "sea-temperature", "°C", 0, 32},
                                           {Field::currents, "currents", "kn", 0, 5}};
    return scales[unsigned(field) <= unsigned(Field::currents) ? unsigned(field) : 0];
}
std::uint32_t weatherColor(Field field, double value, double brightness) {
    if (!std::isfinite(value) || !std::isfinite(brightness))
        return 0;
    constexpr unsigned colors[]{0x2155a6, 0x198be7, 0x15cbce, 0x31c873, 0xc1dc36,
                                0xffce30, 0xff812b, 0xe73849, 0x9f349f};
    auto scale = weatherScale(field);
    auto t = std::clamp((value - scale.low) / (scale.high - scale.low), 0., 1.) * 8;
    int i = int(t);
    unsigned color = 0xff000000;
    for (int k = 0; k < 3; k++) {
        auto channel = [&](int j) { return double((colors[j] >> (16 - k * 8)) & 255); };
        auto next = field == Field::waveDirection ? (i + 1) % 8 : std::min(i + 1, 8);
        color |=
            unsigned(std::lerp(channel(i == 8 && field == Field::waveDirection ? 0 : i), channel(next), t - i) *
                     std::clamp(brightness, 0., 1.))
            << (k * 8);
    }
    return color;
}
namespace forecast {
void identify(WeatherMessage& m, Record& r) {
    auto& p = m.parameter;
    auto& u = m.unit;
    auto surface = m.levelType == "surface";
    auto at = [&](const char* height) { return m.levelType == "heightAboveGround" && m.level == height; };
    auto instant = m.interval.starts_with("instant ");
    if ((p == "10u" || p == "10v") && (at("10") || surface) && instant) {
        m.field = Field::wind;
        r.second = p == "10v";
    } else if ((p == "gust" || p == "10fg" || p == "i10fg") && (surface || at("10")))
        m.field = Field::gusts;
    else if ((p == "msl" || p == "prmsl" || p == "mslet") && (m.levelType == "meanSea" || surface) && instant) {
        m.field = Field::pressure;
        if (u == "Pa")
            r.factor = .01;
        else
            check(u == "hPa", "Unsupported pressure units");
    } else if (p == "swh" && surface && u == "m")
        m.field = Field::waves;
    else if ((p == "perpw" || p == "mwp") && surface && u == "s")
        m.field = Field::wavePeriod;
    else if ((p == "dirpw" || p == "mwd") && surface && (u == "Degree true" || u == "Degree" || u == "degree"))
        m.field = Field::waveDirection;
    else if ((p == "2t" && (surface || at("2"))) || (p == "sst" && surface)) {
        m.field = p == "2t" ? Field::temperature : Field::seaTemperature;
        if (u == "K")
            r.bias = -273.15;
        else
            check(u == "deg C", "Unsupported temperature units");
    } else if (p == "tp" && surface && m.interval.starts_with("accum ")) {
        m.field = Field::precipitation;
        if (u == "m")
            r.factor = 1000;
        else
            check(u == "kg m**-2" || u == "mm", "Unsupported accumulation units");
    } else if (p == "prate" && surface && u == "kg m**-2 s**-1") {
        m.field = Field::rainRate;
        r.factor = 3600;
    } else if ((p == "uo" || p == "vo" || p == "ucurr" || p == "vcurr") &&
               (surface || (m.levelType == "depthBelowSea" && m.level == "0")) && instant) {
        m.field = Field::currents;
        r.second = p == "vo" || p == "vcurr";
    } else {
        m.diagnostic = "Unsupported field, level, statistic or unit";
        return;
    }
    if (m.field == Field::wind || m.field == Field::gusts || m.field == Field::currents) {
        check(u == "m s**-1", "Unsupported speed units");
        r.factor = 3600. / 1852;
    }
}
void index(Source& src) {
    using Key =
        std::tuple<WeatherRun, UtcTime, Field, std::string, std::string, std::string, std::string, bool, int, bool>;
    std::map<Key, std::array<std::optional<size_t>, 2>> groups;
    auto& messages = src.info->messages;
    for (size_t i = 0; i < messages.size(); i++) {
        auto& m = messages[i];
        if (!m.field)
            continue;
        auto f = *m.field;
        if (f != Field::wind && f != Field::currents) {
            src.catalogue[m.run][f].try_emplace(m.valid, i, i);
            continue;
        }
        auto& pair =
            groups[{m.run, m.valid, f, m.levelType, m.level, m.grid, m.interval, m.gridRelative, m.edition,
                    m.parameter == "uo" || m.parameter == "vo"}];
        auto& slot = pair[src.records[i].second];
        if (!slot)
            slot = i;
        m.diagnostic = "Missing matching component";
    }
    for (auto& [key, pair] : groups) {
        if (!pair[0] || !pair[1])
            continue;
        auto& m = messages[*pair[0]];
        m.diagnostic.clear();
        messages[*pair[1]].diagnostic.clear();
        src.catalogue[m.run][*m.field].try_emplace(m.valid, *pair[0], *pair[1]);
    }
    for (auto& [run, fields] : src.catalogue)
        src.info->runs.push_back(run);
    std::ranges::reverse(src.info->runs);
}
std::optional<WeatherValue> FieldData::sample(GeoPosition p) const {
    if (!std::isfinite(p.latitude) || !std::isfinite(p.longitude) || std::abs(p.latitude) > 90)
        return {};
    double x, y;
    const int w = meta.width, h = meta.height;
    bool cyclic = false;
    if (grid.definition.empty()) {
        double delta = std::fmod((p.longitude - grid.lon) * std::copysign(1., grid.dx), 360.);
        if (delta < -1e-7)
            delta += 360;
        x = delta / std::abs(grid.dx);
        y = (p.latitude - grid.lat) / grid.dy;
        cyclic = std::abs(std::abs(grid.dx) * w - 360) < .01;
        if (cyclic && x >= w)
            x = 0;
    } else {
        thread_local std::unique_ptr<PJ, decltype(&proj_destroy)> projection(nullptr, proj_destroy);
        thread_local std::string last;
        if (last != grid.definition) {
            projection.reset(proj_create(nullptr, grid.definition.c_str()));
            last = grid.definition;
        }
        if (!projection)
            return {};
        auto xy = proj_trans(
            projection.get(), PJ_FWD,
            proj_coord(p.longitude * std::numbers::pi / 180, p.latitude * std::numbers::pi / 180, 0, 0));
        x = (xy.xy.x - grid.x0) / grid.dx;
        y = (xy.xy.y - grid.y0) / grid.dy;
    }
    if (!std::isfinite(x) || !std::isfinite(y) || x < -1e-7 || y < -1e-7 || (!cyclic && x > w - 1 + 1e-7) ||
        y > h - 1 + 1e-7)
        return {};
    x = std::max(0., x);
    y = std::max(0., y);
    int left = int(x), top = int(y);
    auto field = *meta.field;
    double u = 0, v = 0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            auto weight = (i ? x - left : 1 - (x - left)) * (j ? y - top : 1 - (y - top));
            if (weight < 1e-12)
                continue;
            auto index = std::min(top + j, h - 1) * w + (cyclic ? (left + i) % w : std::min(left + i, w - 1));
            if (field == Field::waveDirection) {
                double angle = a[index] * std::numbers::pi / 180;
                u += weight * std::sin(angle);
                v += weight * std::cos(angle);
            } else {
                u += weight * a[index];
                if (!b.empty())
                    v += weight * b[index];
            }
        }
    if (!std::isfinite(u) || !std::isfinite(v))
        return {};
    if (b.empty() && field != Field::waveDirection)
        return WeatherValue{field, u, {}};
    double speed = std::hypot(u, v);
    auto bearing = std::fmod(std::atan2(u, v) * 180 / std::numbers::pi + (field == Field::wind ? 540 : 360), 360.);
    if (field == Field::waveDirection) {
        if (speed < 1e-6)
            return {};
        return WeatherValue{field, bearing, {}};
    }
    return WeatherValue{field, speed, speed < .05 || std::abs(p.latitude) == 90
                                          ? std::nullopt : std::optional(bearing)};
}
} // namespace forecast
} // namespace chart_api::chart
