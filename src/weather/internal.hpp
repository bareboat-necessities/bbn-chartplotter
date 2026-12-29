#pragma once
#include <chart_api/chart/weather.hpp>
#include <chart_api/chart/overlay_geometry.hpp>
#include <functional>
#include <map>
#include <cstdio>
#include <mutex>

namespace chart_api::chart::forecast {
using Field = WeatherField;
using Cancel = std::function<bool()>;
using Series = std::map<UtcTime, std::pair<size_t, size_t>>;
using Catalogue = std::map<WeatherRun, std::map<Field, Series>>;
struct Grid {
    double lon{}, lat{}, dx{}, dy{}, central{}, parallel{}, radius{}, x0{}, y0{}, cone{};
    bool columns{}, alternating{};
    std::string definition;
};
struct Record {
    long offset{};
    unsigned part{};
    Grid grid;
    double factor{1}, bias{};
    bool second{};
};
struct Source {
    std::unique_ptr<FILE, decltype(&fclose)> file{nullptr, fclose};
    std::shared_ptr<WeatherInventory> info = std::make_shared<WeatherInventory>();
    std::vector<Record> records;
    Catalogue catalogue;
};
std::shared_ptr<Source> inventory(const std::filesystem::path&, const Cancel&);
void identify(WeatherMessage&, Record&);
void index(Source&);
struct FieldData {
    WeatherMessage meta;
    Grid grid;
    std::vector<float> a, b;
    size_t bytes() const {
        return (a.capacity() + b.capacity()) * sizeof(float);
    }
    std::optional<WeatherValue> sample(GeoPosition) const;
};
using Data = std::shared_ptr<const FieldData>;
using Frame = std::map<Field, Data>;
Data decode(Source&, std::pair<size_t, size_t>, const Cancel&);
using Art = std::vector<DynamicOverlay>;
Art prepare(const Frame&, Field, bool, bool, double, const Cancel&);
void symbols(Art&, const Frame&, const WeatherState&, View, Point, double);
inline void check(bool ok, const char* what) {
    if (!ok)
        throw std::runtime_error(what);
}
} // namespace chart_api::chart::forecast
