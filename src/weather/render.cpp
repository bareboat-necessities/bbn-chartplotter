#include "internal.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <algorithm>
#include <cmath>
#include <thread>

namespace chart_api::chart::forecast {
namespace {
DynamicOverlay overlay(OverlayGeometry geometry, int order) {
    DynamicOverlay item{};
    item.geometry = std::move(geometry);
    item.policy.pickable = false;
    item.policy.zOrder = -10000 + order;
    return item;
}
void shade(Art& art, const FieldData& data, double light, const Cancel& cancel) {
    auto b = data.meta.bounds;
    // The map's Mercator transform clamps the two poles at maximumLatitude.
    auto north = ::chart::toProjected({b.west, b.north}).y;
    auto south = ::chart::toProjected({b.west, b.south}).y;
    if (north <= south)
        return;
    // OverlayRaster interpolates texture coordinates in projected metres.
    // Reproject *every texel* here. Split world copies into short strips.
    int count = std::max(1, int(std::ceil((b.east - b.west) / 45)));
    int width = std::clamp(data.meta.width * 2, 256, 1536) / count;
    int height = std::clamp(data.meta.height * 3, 192, 1024);
    for (int i = 0; i < count; i++) {
        double west = std::lerp(b.west, b.east, double(i) / count),
               east = std::lerp(b.west, b.east, double(i + 1) / count);
        auto image = std::make_shared<OverlayImage>();
        image->width = width;
        image->height = height;
        image->rgba.resize(size_t(width) * height * 4);
        for (int y = 0; y < height; y++) {
            if (y % 32 == 0) {
                check(!cancel(), "Cancelled");
                std::this_thread::yield();
            }
            double lat = ::chart::toGeographic({0, std::lerp(north, south, (y + .5) / height)}).latitude;
            for (int x = 0; x < width; x++) {
                auto value = data.sample({lat, std::lerp(west, east, (x + .5) / width)});
                if (!value)
                    continue;
                auto c = weatherColor(value->field, value->value, light);
                for (int k = 0; k < 4; k++)
                    image->rgba[4 * (y * width + x) + k] = std::uint8_t(c >> (8 * k));
            }
        }
        art.push_back(overlay(
            OverlayRaster{image, {{{west, b.north}, {east, b.north}, {west, b.south}, {east, b.south}}}}, 0));
    }
}
// March on a bounded geographic grid. Keep disjoint segments separate;
// OverlayPaths places each path in the world copy nearest the camera.
bool contourGrid(Art& art, const FieldData& data, int w, int h, const Cancel& cancel) {
    auto b = data.meta.bounds;
    b.north = std::min(b.north, ::chart::maximumLatitude);
    b.south = std::max(b.south, -::chart::maximumLatitude);
    if (b.north <= b.south)
        return true;
    std::vector<double> previous(w + 1), row(w + 1);
    std::map<int, OverlayPaths> paths;
    auto point = [&](double x, double y) {
        return GeoPoint{std::lerp(b.west, b.east, x / w), std::lerp(b.north, b.south, y / h)};
    };
    size_t segments = 0;
    for (int y = 0; y <= h; y++) {
        check(!cancel(), "Cancelled");
        for (int x = 0; x <= w; x++) {
            auto p = point(x, y);
            auto value = data.sample({p.latitude, p.longitude});
            row[x] = value ? value->value : NAN;
            if (!x || !y)
                continue;
            std::array v{previous[x - 1], previous[x], row[x], row[x - 1]};
            if (!std::ranges::all_of(v, [](double z) { return z > 750 && z < 1200; }))
                continue;
            auto [lo, hi] = std::minmax_element(v.begin(), v.end());
            for (int level = 4 * int(std::ceil(*lo / 4)); level < *hi; level += 4) {
                std::array<GeoPoint, 4> hits;
                int n = 0;
                constexpr int u[]{-1, 0, 0, -1}, t[]{-1, -1, 0, 0};
                for (int i = 0; i < 4; i++) {
                    int j = (i + 1) % 4;
                    if ((v[i] > level) == (v[j] > level))
                        continue;
                    auto f = (level - v[i]) / (v[j] - v[i]);
                    hits[n++] = point(x + std::lerp(u[i], u[j], f), y + std::lerp(t[i], t[j], f));
                }
                if (n == 4 && ((v[0] > level) != (v[0] + v[1] + v[2] + v[3] > level * 4)))
                    std::swap(hits[0], hits[2]);
                for (int i = 0; i + 1 < n; i += 2) {
                    if (++segments > 50000)
                        return false;
                    paths[level].paths.push_back({hits[i], hits[i + 1]});
                }
            }
        }
        row.swap(previous);
    }
    for (auto& [level, lines] : paths) {
        auto item = overlay(std::move(lines), 1);
        item.style.lineWidthPixels = 1.45;
        item.applicationId = std::to_string(level);
        art.push_back(std::move(item));
    }
    return true;
}
void contours(Art& art, const FieldData& data, const Cancel& cancel) {
    // Global high-resolution products can exceed the segment budget. Retry
    // from the original field on a coarser grid, preserving the 4 hPa levels.
    // At 16 by 12 even two segments per level per cell fit the bound.
    int w = std::clamp(data.meta.width, 80, 720), h = std::clamp(data.meta.height, 60, 360);
    while (!contourGrid(art, data, w, h, cancel)) {
        w = std::max(16, w / 2);
        h = std::max(12, h / 2);
    }
}
} // namespace
Art prepare(const Frame& frame, Field field, bool isobars, bool shadeField, double light, const Cancel& cancel) {
    Art art;
    if (shadeField)
        shade(art, *frame.at(field), light, cancel);
    if (isobars && frame.contains(Field::pressure))
        contours(art, *frame.at(Field::pressure), cancel);
    for (auto& item : art)
        if (std::holds_alternative<OverlayPaths>(item.geometry))
            item.style.stroke = light < .7 ? 0xffabc3ce : 0xff35220d;
    return art;
}
void symbols(Art& art, const Art& base, const Frame& frame, const WeatherState& state, View view, Point size,
             double light) {
    ::chart::ChartCoordinates camera(view, size, size);
    unsigned ink = light < .7 ? 0xffabc3ce : 0xff35220d;
    std::vector<Point> occupied;
    Art labels;
    for (const auto& item : base) {
        auto paths = std::get_if<OverlayPaths>(&item.geometry);
        if (!paths)
            continue;

        if (labels.size() >= 48)
            continue;
        for (auto& segment : paths->paths) {
            auto p = segment.front();
            auto s = camera.screenAtGeo(p);
            if (s.x < 66 || s.x > size.x - 66 || s.y < 56 || s.y > size.y - 70)
                continue;
            if (std::ranges::any_of(
                    occupied, [&](Point q) { return std::abs(q.x - s.x) < 155 && std::abs(q.y - s.y) < 85; }))
                continue;
            occupied.push_back(s);
            auto backing = overlay(
                OverlayScreenPath{
                    {{s.x - 22, s.y - 20}, {s.x + 22, s.y - 20}, {s.x + 22, s.y - 1}, {s.x - 22, s.y - 1}},
                    true,
                    4},
                3);
            backing.style = {0, light < .7 ? 0xd8231611U : 0xccf6ffffU, 0};
            labels.push_back(std::move(backing));
            auto label = overlay(OverlayText{p, item.applicationId, {0, -10}}, 4);
            label.style.stroke = ink;
            label.style.sizePixels = 15;
            labels.push_back(std::move(label));
            if (labels.size() >= 48)
                break;
        }
    }
    art.insert(art.end(), labels.begin(), labels.end());
    auto vector = state.field == Field::currents ? Field::currents : Field::wind;
    if (!state.windArrows || !frame.contains(vector))
        return;
    double spacing = std::max(76., std::sqrt(size.x * size.y / 400));
    for (double y = spacing / 2; y < size.y - 30; y += spacing)
        for (double x = spacing / 2; x < size.x - 32; x += spacing) {
            if (std::ranges::any_of(occupied,
                                    [&](Point q) { return std::abs(q.x - x) < 34 && std::abs(q.y - y) < 28; }))
                continue;
            auto p = camera.geoAtScreen({x, y});
            auto projected = camera.screenAtGeo(p);
            if (std::hypot(projected.x - x, projected.y - y) > 1)
                continue;
            auto v = frame.at(vector)->sample({p.latitude, p.longitude});
            if (!v || !v->directionTrue)
                continue;
            auto arrow = overlay(OverlaySymbol{p, *v->directionTrue + (vector == Field::wind ? 180 : 0)}, 2);
            arrow.style.fill = ink;
            arrow.style.stroke = light < .7 ? 0xff231611 : 0xfff6ffff;
            arrow.style.lineWidthPixels = 1.3;
            arrow.style.sizePixels = std::clamp(13. + v->value * .35, 14., 24.);
            art.push_back(std::move(arrow));
        }
}
} // namespace chart_api::chart::forecast
