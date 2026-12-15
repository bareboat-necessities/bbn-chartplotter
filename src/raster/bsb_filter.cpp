/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_filter.hpp"

#include <gdal_priv.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace chart::bsb {
namespace {

// Intersect a convex polygon with a half plane. A clipped trapezoid
// acquires at most two vertices at the pixel sides and four at a texel.
struct Polygon {
    std::array<Point, 12> points;
    unsigned size{};

    template<class Distance>
    Polygon clip(Distance distance) const {
        Polygon result;
        if (!size) return result;
        auto a = points[size - 1];
        auto da = distance(a);
        for (unsigned i = 0; i < size; ++i) {
            const auto b = points[i];
            const auto db = distance(b);
            if ((da < 0) != (db < 0)) {
                const auto t = da / (da - db);
                result.points[result.size++] = {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)};
            }
            if (db >= 0) result.points[result.size++] = b;
            a = b;
            da = db;
        }
        return result;
    }

    double area() const {
        // Subtract a local origin before taking cross products. A KAP
        // coordinate can be tens of thousands of times the footprint.
        double sum = 0;
        for (unsigned i = 2; i < size; ++i) {
            const auto a = points[i - 1], b = points[i], o = points[0];
            sum += (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        }
        return std::abs(sum) * 0.5;
    }
};

struct Footprint {
    Point nw, ne, se, sw;

    Point interpolate(double u, double v) const {
        return {std::lerp(std::lerp(nw.x, ne.x, u), std::lerp(sw.x, se.x, u), v),
                std::lerp(std::lerp(nw.y, ne.y, u), std::lerp(sw.y, se.y, u), v)};
    }

    double area() const {
        return std::abs((se.x - nw.x) * (sw.y - ne.y) - (se.y - nw.y) * (sw.x - ne.x)) * 0.5;
    }
};

// One indexed patch at a time. Even the rotated case reads each KAP
// scanline once per strip, independent of the number of intersecting texels.
struct Patch {
    const Palette& palette;
    int x{}, y{}, width{}, height{};
    std::vector<std::uint8_t> indices;

    Pixel at(int u, int v) const {
        return palette[indices[(v - y) * width + u - x]];
    }
};

struct Sum {
    double r{}, g{}, b{}, mass{}, coverage{};

    void add(Pixel p, double area, double contrast = 1) {
        const auto alpha = area * p[3];
        const auto weight = alpha * contrast;
        r += weight * p[0];
        g += weight * p[1];
        b += weight * p[2];
        mass += weight;
        coverage += alpha;
    }

    Pixel color(double area) const {
        if (!(mass > 0 && area > 0)) return {};
        const auto byte = [](double v) { return static_cast<std::uint8_t>(std::clamp(v + 0.5, 0.0, 255.0)); };
        return {byte(r / mass), byte(g / mass), byte(b / mass), byte(coverage / area)};
    }
};

template<class Add>
void integrate(const Patch& patch, const Footprint& cell, const Polygon* part, Add add) {
    if (!part && cell.nw.y == cell.ne.y && cell.sw.y == cell.se.y &&
        cell.nw.x == cell.sw.x && cell.ne.x == cell.se.x) {
        // Most Mercator sheets have separable source axes.
        const auto [left, right] = std::minmax(cell.nw.x, cell.ne.x);
        const auto [top, bottom] = std::minmax(cell.nw.y, cell.sw.y);
        const int x0 = std::max(patch.x, static_cast<int>(std::floor(left)));
        const int x1 = std::min(patch.x + patch.width, static_cast<int>(std::ceil(right)));
        const int y0 = std::max(patch.y, static_cast<int>(std::floor(top)));
        const int y1 = std::min(patch.y + patch.height, static_cast<int>(std::ceil(bottom)));
        for (int y = y0; y < y1; ++y) {
            const auto dy = std::min(bottom, y + 1.0) - std::max(top, double(y));
            for (int x = x0; x < x1; ++x) {
                add(x, y, dy * (std::min(right, x + 1.0) - std::max(left, double(x))));
            }
        }
        return;
    }
    Polygon shape{{cell.nw, cell.ne, cell.se, cell.sw}, 4};
    if (part) shape = *part;
    Bounds extent;
    for (unsigned i = 0; i < shape.size; ++i) extent.include(shape.points[i]);
    if (!extent.valid()) return;
    const int x0 = std::max(patch.x, static_cast<int>(std::floor(extent.west)));
    const int x1 = std::min(patch.x + patch.width, static_cast<int>(std::ceil(extent.east)));
    const int y0 = std::max(patch.y, static_cast<int>(std::floor(extent.south)));
    const int y1 = std::min(patch.y + patch.height, static_cast<int>(std::ceil(extent.north)));
    for (int y = y0; y < y1; ++y) {
        const auto row = shape.clip([&](Point p) { return p.y - y; })
                              .clip([&](Point p) { return y + 1 - p.y; });
        for (int x = x0; x < x1; ++x) {
            const auto area = row.clip([&](Point p) { return p.x - x; })
                                 .clip([&](Point p) { return x + 1 - p.x; }).area();
            if (area > 0) add(x, y, area);
        }
    }
}

// Split a possibly concave PLY ring at the vertices within this row.
// Between consecutive heights crossings are ordered straight edges.
// Only boundary cells need polygon clipping.
struct Edge {
    double top, bottom;
};

struct Cutline {
    std::vector<double> breaks;
    std::vector<Edge> crossings;

    template<class Visit>
    void visit(std::span<const Point> ring, int y, int width, Visit visitCell) {
        breaks = {double(y), y + 1.0};
        for (auto p : ring) if (p.y > y && p.y < y + 1) breaks.push_back(p.y);
        std::ranges::sort(breaks);
        for (std::size_t k = 1; k < breaks.size(); ++k) {
            const auto top = breaks[k - 1], bottom = breaks[k];
            if (bottom == top) continue;
            const auto mid = (top + bottom) * 0.5;
            crossings.clear();
            auto a = ring.back();
            for (auto b : ring) {
                if ((a.y < mid) != (b.y < mid)) {
                    const auto at = [&](double v) { return std::lerp(a.x, b.x, (v - a.y) / (b.y - a.y)); };
                    crossings.push_back({at(top), at(bottom)});
                }
                a = b;
            }
            std::ranges::sort(crossings, {}, [](Edge e) { return e.top + e.bottom; });
            for (std::size_t i = 1; i < crossings.size(); i += 2) {
                const auto l = crossings[i - 1], r = crossings[i];
                const auto bound = [width](double x) { return int(std::clamp(x, -1.0, width + 1.0)); };
                const auto begin = bound(std::floor(std::min(l.top, l.bottom)));
                const auto end = bound(std::ceil(std::max(r.top, r.bottom)));
                for (int x = begin; x < end; ++x) {
                    if (top == y && bottom == y + 1 && std::max(l.top, l.bottom) <= x &&
                        std::min(r.top, r.bottom) >= x + 1) {
                        visitCell(x, nullptr);
                    } else {
                        const Polygon trap{{Point{l.top, top}, Point{r.top, top},
                                            Point{r.bottom, bottom}, Point{l.bottom, bottom}}, 4};
                        auto part = trap.clip([&](Point p) { return p.x - x; })
                                        .clip([&](Point p) { return x + 1 - p.x; });
                        if (part.size >= 3) visitCell(x, &part);
                    }
                }
            }
        }
    }
};

} // namespace

bool filterStrip(GDALRasterBand& band, const Palette& palette, std::span<const Point> grid,
                 std::span<const Point> cutline, Raster& output, unsigned first, unsigned rows,
                 RasterScaling scaling, ResourceReservation& work, std::stop_token stop) {
    Bounds extent;
    for (auto p : grid) extent.include(p);
    const auto limit = [](double value, int end) { return int(std::clamp(value, 0.0, double(end))); };
    const int x0 = limit(std::floor(extent.west) - 2, band.GetXSize());
    const int y0 = limit(std::floor(extent.south) - 2, band.GetYSize());
    const int x1 = limit(std::ceil(extent.east) + 2, band.GetXSize());
    const int y1 = limit(std::ceil(extent.north) + 2, band.GetYSize());
    if (x1 <= x0 || y1 <= y0) return true;
    const auto stride = output.width + 3;
    const auto pitch = output.width + 2;
    const auto pixels = std::size_t(x1 - x0) * (y1 - y0);
    const auto bytes = pixels + band.GetXSize() + pitch * sizeof(Sum) +
        (cutline.size() + 2) * (sizeof(Edge) + sizeof(double));
    if (pixels > (4U << 20) || !work.tryGrow(bytes)) {
        throw ResourcePressure("BSB filter patch exceeds available memory");
    }

    Patch patch{palette, x0, y0, x1 - x0, y1 - y0, std::vector<std::uint8_t>(pixels)};
    std::vector<std::uint8_t> scanline(band.GetXSize());
    for (int y = y0; y < y1; ++y) {
        if (stop.stop_requested()) return false;
        if (band.ReadBlock(0, y, scanline.data()) != CE_None) {
            throw std::runtime_error("Cannot decode a BSB panel scanline");
        }
        std::copy_n(scanline.data() + x0, patch.width, patch.indices.data() + (y - y0) * patch.width);
    }

    Cutline mask;
    mask.breaks.reserve(cutline.size() + 2);
    mask.crossings.reserve(cutline.size());
    std::vector<Sum> sums(pitch);
    const auto footprint = [&](int x, int y) {
        const auto i = (y + 1 - first) * stride + (x + 1);
        return Footprint{grid[i], grid[i + 1], grid[i + 1 + stride], grid[i + stride]};
    };
    (void)scaling;
    for (int y = int(first); y < int(first + rows); ++y) {
        if (stop.stop_requested()) return false;
        std::ranges::fill(sums, Sum{});
        mask.visit(cutline, y, output.width, [&](int x, Polygon* part) {
            const auto cell = footprint(x, y);
            if (part) {
                for (unsigned i = 0; i < part->size; ++i) {
                    auto& p = part->points[i];
                    p = cell.interpolate(p.x - x, p.y - y);
                }
            }
            auto& sum = sums[x + 1];
            integrate(patch, cell, part, [&](int u, int v, double weight) {
                sum.add(patch.at(u, v), weight);
            });
        });
        for (int x = 0; x < int(output.width); ++x) {
            const auto color = sums[x + 1].color(footprint(x, y).area());
            std::ranges::copy(color, output.rgba.data() + (y * output.width + x) * 4);
        }
    }
    return true;
}

} // namespace chart::bsb
