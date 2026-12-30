#pragma once
#include <ogr_geometry.h>
#include <algorithm>
#include <cmath>
#include <type_traits>
#include <vector>

namespace chart_api::chart::routing {
// GDAL 3.10 has no constructor for this.
inline OGRPolygon rectangle(const OGREnvelope &box) {
    OGRLinearRing ring;
    ring.addPoint(box.MinX, box.MinY);
    ring.addPoint(box.MaxX, box.MinY);
    ring.addPoint(box.MaxX, box.MaxY);
    ring.addPoint(box.MinX, box.MaxY);
    ring.closeRings();
    OGRPolygon result;
    result.addRing(&ring);
    return result;
}

// The vertices of a shape in runs with their own boxes. A small window skips
// most of a long shore. Longitudes continue across the date line.
struct Outline {
    struct Point {
        double x{}, y{};
    };
    struct Run {
        size_t first{}, last{};
        OGREnvelope box;
        // Number of its polygon, or zero for a point or a line.
        size_t area{};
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
    void shift(double x) {
        if (!x)
            return;
        for (auto &p : points)
            p.x += x;
        for (auto &run : runs)
            run.box.MinX += x, run.box.MaxX += x;
        box.MinX += x, box.MaxX += x;
    }
    bool meets(const OGREnvelope &window) const { return !runs.empty() && box.Intersects(window); }

private:
    size_t areas{};

    double previous(const OGRSimpleCurve &line) const { return points.empty() ? line.getX(0) : points.back().x; }
    // Continue from a longitude close to the line.
    void add(const OGRSimpleCurve &line, double from, size_t area = 0) {
        constexpr size_t length = 64;
        const size_t start = points.size();
        double turns = 0;
        for (int i = 0; i < line.getNumPoints(); ++i) {
            const double x = line.getX(i), y = line.getY(i);
            // Left out here. The check of a route rejects the geometry.
            if (!std::isfinite(x) || !std::isfinite(y))
                continue;
            // An edge around the whole world is meant like that.
            if (const double step = from - x - turns; std::abs(step) > 180 && std::abs(step) < 360)
                turns += std::copysign(360, step);
            points.push_back({from = x + turns, y});
        }
        // Neighbouring runs share a vertex.
        for (size_t i = start; i + 1 < points.size(); i += length)
            close(i, std::min(i + length, points.size() - 1), area);
    }
    void close(size_t first, size_t last, size_t area = 0) {
        Run run{first, last, {}, area};
        for (size_t i = first; i <= last; ++i)
            run.box.Merge(points[i].x, points[i].y);
        runs.push_back(run);
    }
    void add(const OGRGeometry &shape) {
        const auto type = wkbFlatten(shape.getGeometryType());
        if (type == wkbPoint) {
            const auto &point = *shape.toPoint();
            if (shape.IsEmpty() || !std::isfinite(point.getX()) || !std::isfinite(point.getY()))
                return;
            points.push_back({point.getX(), point.getY()});
            close(points.size() - 1, points.size() - 1);
        } else if (type == wkbLineString) {
            if (!shape.IsEmpty())
                add(*shape.toLineString(), previous(*shape.toLineString()));
        } else if (type == wkbPolygon) {
            if (shape.IsEmpty())
                return;
            const auto &polygon = *shape.toPolygon();
            const size_t first = runs.size(), area = ++areas;
            add(*polygon.getExteriorRing(), previous(*polygon.getExteriorRing()), area);
            // The holes lie within it, however far from each other.
            OGREnvelope shore;
            for (size_t i = first; i < runs.size(); ++i)
                shore.Merge(runs[i].box);
            for (int i = 0; i < polygon.getNumInteriorRings(); ++i)
                add(*polygon.getInteriorRing(i), (shore.MinX + shore.MaxX) / 2, area);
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
    // and one past the last cell of every row of them if it takes two. Those
    // where parts of the shape overlap come more than once.
    template <class Fn> void fill(const Outline &shape, const Fn &fn) const {
        if (shape.dimension != 2)
            return;
        Crossings crossings{{}, std::vector<char>(rows)};
        const auto window = box();
        size_t area = 0;
        for (const auto &run : shape.runs) {
            if (!run.area || run.box.MinY > window.MaxY || run.box.MaxY < window.MinY || run.box.MinX > window.MaxX)
                continue;
            if (area && run.area != area)
                spans(crossings, fn);
            area = run.area;
            // Before the first column only the number of crossings counts. It
            // is even or odd like that of a straight line.
            if (run.box.MaxX < window.MinX)
                cross(crossings, shape.points[run.first], shape.points[run.last]);
            else
                for (size_t i = run.first; i < run.last; ++i)
                    cross(crossings, shape.points[i], shape.points[i + 1]);
        }
        if (area)
            spans(crossings, fn);
    }
    // Call fn for every cell that a point, a line or a boundary touches. A
    // path between neighbouring cells cannot slip through diagonally.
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
        inside.clear();
        std::ranges::fill(crossings.before, 0);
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
};
} // namespace chart_api::chart::routing
