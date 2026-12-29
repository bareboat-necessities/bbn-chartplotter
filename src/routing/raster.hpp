#pragma once
#include <ogr_geometry.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace chart_api::chart::routing {
// Cells of a regular grid under a geometry. Rows ascend with y.
struct Raster {
    double west{}, south{}, dx{1}, dy{1};
    int columns{}, rows{};

    size_t count() const { return size_t(columns) * rows; }

    // Call fn for every cell with its centre inside an area.
    template <class Fn> void fill(const OGRGeometry &shape, const Fn &fn) const {
        std::vector<std::pair<int, double>> crossings;
        polygons(shape, [&](const OGRPolygon &polygon) {
            crossings.clear();
            for (const auto *ring : polygon)
                for (int i = 1; i < ring->getNumPoints(); ++i) {
                    double x0 = column(ring->getX(i - 1)), y0 = row(ring->getY(i - 1)) - .5;
                    double x1 = column(ring->getX(i)), y1 = row(ring->getY(i)) - .5;
                    if (y0 > y1)
                        std::swap(x0, x1), std::swap(y0, y1);
                    const int last = int(std::clamp<double>(std::ceil(y1), 0, rows));
                    for (int y = int(std::clamp<double>(std::ceil(y0), 0, rows)); y < last; ++y)
                        crossings.emplace_back(y, x0 + (y - y0) / (y1 - y0) * (x1 - x0) - .5);
                }
            std::ranges::sort(crossings);
            for (size_t i = 0; i + 1 < crossings.size(); i += 2) {
                const auto [y, from] = crossings[i];
                const int last = int(std::clamp<double>(std::ceil(crossings[i + 1].second), 0, columns));
                for (int x = int(std::clamp<double>(std::ceil(from), 0, columns)); x < last; ++x)
                    fn(size_t(y) * columns + x);
            }
        });
    }
    // Call fn for every cell that a line or a boundary touches. A path
    // between neighbouring cells cannot slip through diagonally.
    template <class Fn> void trace(const OGRGeometry &shape, const Fn &fn) const {
        lines(shape, [&](const OGRSimpleCurve &line) {
            for (int i = 1; i < line.getNumPoints(); ++i) {
                double x0 = column(line.getX(i - 1)), y0 = row(line.getY(i - 1));
                double x1 = column(line.getX(i)), y1 = row(line.getY(i));
                if (y0 > y1)
                    std::swap(x0, x1), std::swap(y0, y1);
                if (y1 < 0 || y0 >= rows)
                    continue;
                const int last = int(std::min<double>(rows - 1, std::floor(y1)));
                for (int y = int(std::max(0., std::floor(y0))); y <= last; ++y) {
                    const auto at = [&](double level) {
                        return x0 + (std::clamp(level, y0, y1) - y0) / (y1 - y0) * (x1 - x0);
                    };
                    double from = y1 > y0 ? at(y) : x0, to = y1 > y0 ? at(y + 1) : x1;
                    if (from > to)
                        std::swap(from, to);
                    if (to < 0 || from >= columns)
                        continue;
                    const int end = int(std::min<double>(columns - 1, std::floor(to)));
                    for (int x = int(std::max(0., std::floor(from))); x <= end; ++x)
                        fn(size_t(y) * columns + x);
                }
            }
        });
    }
    // Number of steps to the nearest cell that is not open, up to a limit.
    std::vector<std::uint8_t> clearance(const auto &open, std::uint8_t limit) const {
        std::vector<std::uint8_t> room(count());
        for (size_t i = 0; i < room.size(); ++i)
            room[i] = open(i) ? limit : 0;
        const auto relax = [&](int x, int y, std::initializer_list<std::pair<int, int>> steps) {
            auto &here = room[size_t(y) * columns + x];
            for (auto [dx, dy] : steps) {
                const int u = x + dx, v = y + dy;
                if (here && u >= 0 && v >= 0 && u < columns && v < rows)
                    here = std::min<std::uint8_t>(here, room[size_t(v) * columns + u] + 1);
            }
        };
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < columns; ++x)
                relax(x, y, {{-1, 0}, {-1, -1}, {0, -1}, {1, -1}});
        for (int y = rows; y--;)
            for (int x = columns; x--;)
                relax(x, y, {{1, 0}, {1, 1}, {0, 1}, {-1, 1}});
        return room;
    }

private:
    double column(double x) const { return (x - west) / dx; }
    double row(double y) const { return (y - south) / dy; }

    template <class Fn> void polygons(const OGRGeometry &shape, const Fn &fn) const {
        const auto type = wkbFlatten(shape.getGeometryType());
        if (type == wkbPolygon)
            fn(*shape.toPolygon());
        else if (OGR_GT_IsSubClassOf(type, wkbGeometryCollection))
            for (const auto *part : *shape.toGeometryCollection())
                polygons(*part, fn);
    }
    template <class Fn> void lines(const OGRGeometry &shape, const Fn &fn) const {
        const auto type = wkbFlatten(shape.getGeometryType());
        if (type == wkbLineString)
            fn(*shape.toLineString());
        else if (type == wkbPolygon) {
            for (const auto *ring : *shape.toPolygon())
                fn(*ring);
        } else if (OGR_GT_IsSubClassOf(type, wkbGeometryCollection))
            for (const auto *part : *shape.toGeometryCollection())
                lines(*part, fn);
    }
};
} // namespace chart_api::chart::routing
