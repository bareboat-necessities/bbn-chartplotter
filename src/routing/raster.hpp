#pragma once
#include <ogr_geometry.h>
#include <algorithm>
#include <cmath>
#include <type_traits>
#include <vector>

namespace chart_api::chart::routing {
// The vertices of a shape in runs with their own boxes. A small window skips
// most of a long shore.
struct Outline {
    struct Point {
        double x{}, y{};
    };
    struct Run {
        size_t first{}, last{};
        OGREnvelope box;
    };
    std::vector<Point> points;
    std::vector<Run> runs;
    OGREnvelope box;
    // Zero for points, one for lines and two for areas.
    int dimension{};

    Outline() = default;
    explicit Outline(const OGRGeometry &shape) : dimension(shape.getDimension()) {
        add(shape);
        for (const auto &run : runs)
            box.Merge(run.box);
    }
    bool meets(const OGREnvelope &window) const { return !runs.empty() && box.Intersects(window); }

private:
    void add(const OGRSimpleCurve &line) {
        constexpr size_t length = 64;
        const size_t start = points.size(), count = line.getNumPoints();
        for (size_t i = 0; i < count; ++i)
            points.push_back({line.getX(int(i)), line.getY(int(i))});
        // Neighbouring runs share a vertex.
        for (size_t i = 0; i + 1 < count; i += length)
            close(start + i, start + std::min(i + length, count - 1));
    }
    void close(size_t first, size_t last) {
        Run run{first, last, {}};
        for (size_t i = first; i <= last; ++i)
            run.box.Merge(points[i].x, points[i].y);
        runs.push_back(run);
    }
    void add(const OGRGeometry &shape) {
        const auto type = wkbFlatten(shape.getGeometryType());
        if (type == wkbPoint) {
            if (shape.IsEmpty())
                return;
            points.push_back({shape.toPoint()->getX(), shape.toPoint()->getY()});
            close(points.size() - 1, points.size() - 1);
        } else if (type == wkbLineString) {
            add(static_cast<const OGRSimpleCurve &>(*shape.toLineString()));
        } else if (type == wkbPolygon) {
            for (const auto *ring : *shape.toPolygon())
                add(static_cast<const OGRSimpleCurve &>(*ring));
        } else if (OGR_GT_IsSubClassOf(type, wkbGeometryCollection)) {
            for (const auto *part : *shape.toGeometryCollection())
                add(*part);
        }
    }
};

// Cells of a regular grid under a geometry. Rows ascend with y.
struct Raster {
    double west{}, south{}, dx{1}, dy{1};
    int columns{}, rows{};

    size_t count() const { return size_t(columns) * rows; }
    OGREnvelope box() const {
        OGREnvelope result;
        result.Merge(west, south);
        result.Merge(west + columns * dx, south + rows * dy);
        return result;
    }

    // Call fn for every cell with its centre inside an area, or for the first
    // and one past the last cell of every row of them if it takes two.
    template <class Fn> void fill(const OGRGeometry &shape, const Fn &fn) const {
        polygons(shape, [&](const OGRPolygon &polygon) {
            Crossings crossings{{}, std::vector<char>(rows)};
            for (const auto *ring : polygon)
                for (int i = 1; i < ring->getNumPoints(); ++i)
                    cross(crossings, {ring->getX(i - 1), ring->getY(i - 1)}, {ring->getX(i), ring->getY(i)});
            spans(crossings, fn);
        });
    }
    template <class Fn> void fill(const Outline &shape, const Fn &fn) const {
        if (shape.dimension != 2)
            return;
        Crossings crossings{{}, std::vector<char>(rows)};
        const auto window = box();
        for (const auto &run : shape.runs) {
            if (run.box.MinY > window.MaxY || run.box.MaxY < window.MinY || run.box.MinX > window.MaxX)
                continue;
            // Before the first column only the number of crossings counts. It
            // is even or odd like that of a straight line.
            if (run.box.MaxX < window.MinX)
                cross(crossings, shape.points[run.first], shape.points[run.last]);
            else
                for (size_t i = run.first; i < run.last; ++i)
                    cross(crossings, shape.points[i], shape.points[i + 1]);
        }
        spans(crossings, fn);
    }
    // Call fn for every cell that a point, a line or a boundary touches. A
    // path between neighbouring cells cannot slip through diagonally.
    template <class Fn> void trace(const OGRGeometry &shape, const Fn &fn) const {
        lines(shape, [&](const OGRSimpleCurve &line) {
            for (int i = 1; i < line.getNumPoints(); ++i)
                walk({line.getX(i - 1), line.getY(i - 1)}, {line.getX(i), line.getY(i)}, fn);
        });
    }
    template <class Fn> void trace(const Outline &shape, const Fn &fn) const {
        const auto window = box();
        for (const auto &run : shape.runs) {
            if (!run.box.Intersects(window))
                continue;
            if (run.first == run.last)
                walk(shape.points[run.first], shape.points[run.first], fn);
            for (size_t i = run.first; i < run.last; ++i)
                walk(shape.points[i], shape.points[i + 1], fn);
        }
    }

private:
    using Point = Outline::Point;
    struct Crossings {
        std::vector<std::pair<int, double>> inside;
        // Whether the first cell of a row starts inside the area.
        std::vector<char> before;
    };

    double column(double x) const { return (x - west) / dx; }
    double row(double y) const { return (y - south) / dy; }

    void cross(Crossings &crossings, Point a, Point b) const {
        double x0 = column(a.x), y0 = row(a.y) - .5, x1 = column(b.x), y1 = row(b.y) - .5;
        if (y0 > y1)
            std::swap(x0, x1), std::swap(y0, y1);
        const int first = int(std::clamp<double>(std::ceil(y0), 0, rows));
        const int last = int(std::clamp<double>(std::ceil(y1), 0, rows));
        const bool left = std::max(x0, x1) <= .5;
        for (int y = first; y < last; ++y) {
            const double x = left ? 0 : x0 + (y - y0) / (y1 - y0) * (x1 - x0) - .5;
            if (x <= 0)
                crossings.before[y] ^= 1;
            else if (x < columns) // What lies beyond leaves a row open to the right.
                crossings.inside.emplace_back(y, x);
        }
    }
    template <class Fn> void spans(Crossings &crossings, const Fn &fn) const {
        auto &inside = crossings.inside;
        std::ranges::sort(inside);
        auto next = inside.begin();
        for (int y = 0; y < rows; ++y) {
            bool open = crossings.before[y];
            for (int x = 0; x < columns; open = !open) {
                const bool more = next != inside.end() && next->first == y;
                const int end = more ? std::min(columns, int(std::ceil((next++)->second))) : columns;
                if (open && x < end) {
                    const size_t start = size_t(y) * columns;
                    if constexpr (std::is_invocable_v<Fn, size_t, size_t>)
                        fn(start + x, start + end);
                    else
                        for (int i = x; i < end; ++i)
                            fn(start + i);
                }
                x = end;
            }
            while (next != inside.end() && next->first == y)
                ++next;
        }
    }
    template <class Fn> void walk(Point a, Point b, const Fn &fn) const {
        double x0 = column(a.x), y0 = row(a.y), x1 = column(b.x), y1 = row(b.y);
        if (y0 > y1)
            std::swap(x0, x1), std::swap(y0, y1);
        if (y1 < 0 || y0 >= rows)
            return;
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
