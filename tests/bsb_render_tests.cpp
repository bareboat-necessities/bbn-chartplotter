/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Compares the KAP decoder, projection and filter with plain references. The
// filter keeps fonts and contours legible, so a faster loop must not change it.
#include "raster/bsb_chart.hpp"
#include "raster/bsb_filter.hpp"
#include "raster/bsb_projection.hpp"
#include "raster/bsb_scanlines.hpp"
#include "raster/raster_tile_cache.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace chart;
using bsb::Pixel;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

struct Scratch {
    fs::path path;
    Scratch() {
        auto name = (fs::temp_directory_path() / "bsb-render-XXXXXX").string();
        require(mkdtemp(name.data()) != nullptr, "Cannot create temporary directory");
        path = name;
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

// ---------------------------------------------------------------------------
// The definition of the filter, one pixel at a time.

using Shape = std::vector<Point>;

Shape clip(const Shape& shape, const std::function<double(Point)>& distance) {
    Shape result;
    for (std::size_t i = 0; i < shape.size(); ++i) {
        const auto a = shape[(i + shape.size() - 1) % shape.size()], b = shape[i];
        const auto da = distance(a), db = distance(b);
        if ((da < 0) != (db < 0)) {
            const auto t = da / (da - db);
            result.push_back({std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)});
        }
        if (db >= 0) result.push_back(b);
    }
    return result;
}

Shape clipBox(Shape shape, double x, double y) {
    shape = clip(shape, [=](Point p) { return p.x - x; });
    shape = clip(shape, [=](Point p) { return x + 1 - p.x; });
    shape = clip(shape, [=](Point p) { return p.y - y; });
    return clip(shape, [=](Point p) { return y + 1 - p.y; });
}

double shapeArea(const Shape& shape) {
    double sum = 0;
    for (std::size_t i = 2; i < shape.size(); ++i) {
        const auto o = shape[0], a = shape[i - 1], b = shape[i];
        sum += (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    }
    return std::abs(sum) / 2;
}

double ramp(double from, double to, double x) {
    const auto t = std::clamp((x - from) / (to - from), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

double strength(double footprint) {
    return ramp(1.1, 1.85, footprint) * (0.30 - 0.15 * ramp(2.9, 5.3, footprint)) * (1 - ramp(6, 12, footprint));
}

bool dark(Pixel p) { return p[0] < 128 && p[1] < 128 && p[2] < 128; }

struct Average {
    double r{}, g{}, b{}, mass{}, coverage{};

    void add(Pixel p, double area, double contrast = 1) {
        const auto alpha = area * p[3], weight = alpha * contrast;
        r += weight * p[0];
        g += weight * p[1];
        b += weight * p[2];
        mass += weight;
        coverage += alpha;
    }
    Pixel color(double area) const {
        if (mass <= 0 || area <= 0) return {};
        const auto byte = [](double v) { return static_cast<std::uint8_t>(std::clamp(v + 0.5 + 1e-7, 0.0, 255.0)); };
        return {byte(r / mass), byte(g / mass), byte(b / mass), byte(coverage / area)};
    }
};

struct Sheet {
    int width, height;
    bsb::Palette palette{};
    std::vector<std::uint8_t> ink;
    std::vector<Pixel> enlarged;

    Sheet(int w, int h) : width(w), height(h), ink(std::size_t(w) * h) {}
    Pixel at(int x, int y) const { return palette[ink[std::size_t(y) * width + x]]; }
    Pixel& fine(int x, int y) { return enlarged[std::size_t(y) * 3 * width + x]; }
    Pixel fine(int x, int y) const { return enlarged[std::size_t(y) * 3 * width + x]; }

    // Changing this pixel must neither break nor join a stroke.
    bool changeable(int x, int y) const {
        std::array<bool, 9> set{};
        for (int i = 0; i < 9; ++i) set[i] = dark(fine(x + i % 3 - 1, y + i / 3 - 1));
        const auto touching = [&](bool ink8) {
            std::array<bool, 9> seen{};
            int count = 0;
            for (int start = 0; start < 9; ++start) {
                if (start == 4 || seen[start] || set[start] != ink8 || (!ink8 && start % 2 == 0)) continue;
                ++count;
                std::vector<int> open{start};
                seen[start] = true;
                while (!open.empty()) {
                    const int p = open.back();
                    open.pop_back();
                    for (int q = 0; q < 9; ++q) {
                        const int dx = std::abs(p % 3 - q % 3), dy = std::abs(p / 3 - q / 3);
                        const bool adjacent = ink8 ? std::max(dx, dy) == 1 : dx + dy == 1;
                        if (q == 4 || seen[q] || set[q] != ink8 || !adjacent) continue;
                        seen[q] = true;
                        open.push_back(q);
                    }
                }
            }
            return count;
        };
        return touching(true) == 1 && touching(false) == 1;
    }

    void smoothBlock(int x, int y) {
        const auto center = at(x, y);
        if (center[3] != 255) return;
        std::array<std::pair<int, Pixel>, 9> changes{};
        for (const int dy : {-1, 1}) for (const int dx : {-1, 1}) {
            auto color = at(x + dx, y);
            if (color == center || color[3] != 255) continue;
            const auto other = at(x, y + dy);
            if (color != other) {
                const auto paper = [](Pixel p) { return std::min({p[0], p[1], p[2]}) >= 144; };
                if (!dark(center) || other[3] != 255 || !paper(color) || !paper(other)) continue;
                const auto diagonal = at(x + dx, y + dy);
                if (diagonal != color && diagonal != other) continue;
                color = diagonal;
            }
            const auto inside = [&](int i, int j) { return at(x + i * dx, y + j * dy) == center; };
            const bool saddle = inside(1, 1);
            if (saddle && dark(center)) continue;
            const bool alongX = inside(-1, 0), alongY = inside(0, -1);
            const bool flat = alongX && !inside(-1, 1), steep = alongY && !inside(1, -1);
            const bool longRun = (flat && inside(-2, 0) && !inside(-2, 1)) ||
                                 (steep && inside(0, -2) && !inside(1, -2));
            const auto propose = [&](int u, int v, int weight) {
                auto& target = changes[4 + 3 * dy * v + dx * u];
                if (weight > target.first) target = {weight, color};
            };
            if (!alongX && !alongY && !saddle) {
                propose(1, 1, inside(1, -1) && inside(-1, 1) ? 14 : 7);
            } else if (flat && steep) {
                const bool square = inside(-1, -1) && inside(-2, 0) && inside(0, -2) &&
                    !inside(-2, 1) && !inside(1, -2);
                propose(1, 1, square ? 3 : 12);
            } else if ((flat && !inside(1, -1)) || (steep && !inside(-1, 1))) {
                propose(1, 1, 5);
            } else {
                propose(1, 1, 16);
                propose(0, 1, flat ? (longRun ? 14 : 11) : 2);
                propose(1, 0, steep ? (longRun ? 14 : 11) : 2);
                if (flat) propose(-1, 1, longRun ? 7 : 3);
                if (steep) propose(1, -1, longRun ? 7 : 3);
            }
        }
        for (int i = 0; i < 9; ++i) {
            const auto [weight, color] = changes[i];
            if (!weight) continue;
            const int u = 3 * x + i % 3, v = 3 * y + i / 3;
            Pixel proposal = center;
            for (int c = 0; c < 3; ++c) {
                proposal[c] = static_cast<std::uint8_t>(((16 - weight) * center[c] + weight * color[c] + 8) / 16);
            }
            if (dark(proposal) == dark(fine(u, v)) || changeable(u, v)) fine(u, v) = proposal;
        }
    }

    void soften() {
        const auto before = enlarged;
        const auto old = [&](int x, int y) { return before[std::size_t(y) * 3 * width + x]; };
        for (int y = 2; y < 3 * height - 2; ++y) for (int x = 2; x < 3 * width - 2; ++x) {
            if (x % 3 == 1 && y % 3 == 1) continue;
            const auto center = old(x, y);
            const auto run = [&](int dx, int dy, int from, int to) {
                for (int i = from; i <= to; ++i) if (old(x + i * dx, y + i * dy) != center) return false;
                return true;
            };
            if ((run(1, 0, -1, 1) && run(0, 1, -1, 1)) || run(1, 0, -2, 2) || run(0, 1, -2, 2)) continue;
            Pixel low = center, high = center;
            std::array<int, 3> sum{};
            for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) {
                const auto p = old(x + i, y + j);
                for (int c = 0; c < 3; ++c) {
                    low[c] = std::min(low[c], p[c]);
                    high[c] = std::max(high[c], p[c]);
                    sum[c] += (3 - std::abs(i)) * (3 - std::abs(j)) * p[c];
                }
                low[3] = std::min(low[3], p[3]);
            }
            if (low[3] != 255) continue;
            auto softened = center;
            for (int c = 0; c < 3; ++c) {
                const int value = (4 * sum[c] - 81 * (low[c] + high[c]) + 81) / 162;
                softened[c] = static_cast<std::uint8_t>(std::clamp<int>(value, low[c], high[c]));
            }
            if (dark(softened) == dark(center)) fine(x, y) = softened;
        }
    }

    void enlarge() {
        enlarged.resize(ink.size() * 9);
        for (int y = 0; y < 3 * height; ++y) for (int x = 0; x < 3 * width; ++x) fine(x, y) = at(x / 3, y / 3);
        for (int row = 0; row < 2; ++row) for (int column = 0; column < 2; ++column) {
            for (int y = 2 + row; y + 2 < height; y += 2) {
                for (int x = 2 + column; x + 2 < width; x += 2) smoothBlock(x, y);
            }
        }
        soften();
    }

    double originalWeight(Point center) const {
        const int u = static_cast<int>(center.x), v = static_cast<int>(center.y);
        const int left = u - (center.x < u + 0.5), top = v - (center.y < v + 0.5);
        const std::array around{at(left, top), at(left + 1, top), at(left, top + 1), at(left + 1, top + 1)};
        for (const auto p : around) if (p[3] != 255) return 0;
        for (const auto p : around) {
            const auto level = std::max({p[0], p[1], p[2]});
            if (level >= 80 && level <= 176) return 0.75;
        }
        const auto r = std::max(std::abs(center.x - u - 0.5), std::abs(center.y - v - 0.5));
        return 0.75 * (1 - ramp(0.16, 0.32, r));
    }
};

using Grid = std::function<Point(double, double)>;

template<class Add>
void overlaps(const Shape& shape, Add add) {
    if (shape.size() < 3) return;
    const auto [west, east] = std::ranges::minmax(shape, {}, &Point::x);
    const auto [north, south] = std::ranges::minmax(shape, {}, &Point::y);
    for (int y = static_cast<int>(std::floor(north.y)); y < std::ceil(south.y); ++y) {
        for (int x = static_cast<int>(std::floor(west.x)); x < std::ceil(east.x); ++x) {
            const auto area = shapeArea(clipBox(shape, x, y));
            // Clipping a concave outline can leave a sliver of rounding error.
            if (area > 1e-12) add(x, y, area);
        }
    }
}

Pixel reference(const Sheet& sheet, const Grid& grid, const Shape& ring, RasterScaling mode, int x, int y,
                bool guideOnly = false) {
    const Shape cell{grid(x, y), grid(x + 1, y), grid(x + 1, y + 1), grid(x, y + 1)};
    const auto area = shapeArea(cell), scale = std::sqrt(area);
    const auto part = clipBox(ring, x, y);
    // A row with a corner of the outline is averaged in parts, even inside it.
    const bool whole = std::abs(shapeArea(part) - 1) < 1e-12 &&
        std::ranges::none_of(ring, [&](Point p) { return p.y > y && p.y < y + 1; });
    Average sum;
    const auto plain = [&](int u, int v, double weight) { sum.add(sheet.at(u, v), weight); };
    if (!whole) {
        // Clip the outline within the pixel and carry it to the source.
        Shape source;
        for (const auto p : part) {
            const auto u = p.x - x, v = p.y - y;
            source.push_back({std::lerp(std::lerp(cell[0].x, cell[1].x, u), std::lerp(cell[3].x, cell[2].x, u), v),
                              std::lerp(std::lerp(cell[0].y, cell[1].y, u), std::lerp(cell[3].y, cell[2].y, u), v)});
        }
        overlaps(source, plain);
        return sum.color(area);
    }
    if (guideOnly) {
        overlaps(cell, plain);
        return sum.color(area);
    }
    if (scale < 0.8) {
        const Point center{(cell[0].x + cell[1].x + cell[2].x + cell[3].x) / 4,
                           (cell[0].y + cell[1].y + cell[2].y + cell[3].y) / 4};
        const auto blend = 1 - ramp(0.5, 0.8, scale);
        const auto keep = blend * sheet.originalWeight(center);
        sum.add(sheet.at(static_cast<int>(center.x), static_cast<int>(center.y)), keep * area);
        auto fine = cell;
        for (auto& p : fine) p = {3 * p.x, 3 * p.y};
        overlaps(fine, [&](int u, int v, double weight) {
            const auto w = weight * (1 - keep) / 9;
            sum.add(sheet.at(u / 3, v / 3), w * (1 - blend));
            sum.add(sheet.fine(u, v), w * blend);
        });
        return sum.color(area);
    }
    const auto average = mode == RasterScaling::detail ? reference(sheet, grid, ring, mode, x, y, true) : Pixel{};
    const auto exponent = strength(scale);
    if (average[3] != 255 || exponent <= 0) {
        overlaps(cell, plain);
        return sum.color(area);
    }
    Average guide;
    for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
        guide.add(reference(sheet, grid, ring, mode, x + i, y + j, true), (2 - std::abs(i)) * (2 - std::abs(j)));
    }
    const auto index = std::min(29U, static_cast<unsigned>(100 * exponent));
    const auto fraction = 100 * exponent - index;
    overlaps(cell, [&](int u, int v, double weight) {
        const auto p = sheet.at(u, v);
        const auto distance = std::floor(std::hypot(p[0] - guide.r / guide.mass, p[1] - guide.g / guide.mass,
                                                    p[2] - guide.b / guide.mass) + 0.5);
        const auto power = [&](unsigned i) { return double(float(std::pow(std::max(1.0, distance), i * 0.01))); };
        sum.add(p, weight, std::lerp(power(index), power(index + 1), fraction));
    });
    return sum.color(area);
}

// ---------------------------------------------------------------------------

// Soundings, contours, fills and stray marks in the inks of a printed chart.
Sheet drawing(unsigned seed, int size) {
    std::mt19937 random(seed);
    const auto pick = [&](int n) { return static_cast<int>(random() % n); };
    Sheet sheet(size, size);
    sheet.palette[0] = {255, 255, 255, 255};
    sheet.palette[1] = {0, 0, 0, 255};
    sheet.palette[2] = {184, 214, 240, 255};
    sheet.palette[3] = {250, 226, 150, 255};
    sheet.palette[4] = {196, 50, 160, 255};
    sheet.palette[5] = {120, 124, 118, 255};
    sheet.palette[6] = {30, 60, 90, 255};
    sheet.palette[7] = {0, 0, 0, 0};
    const auto put = [&](int x, int y, int ink) {
        if (x >= 0 && y >= 0 && x < size && y < size) sheet.ink[std::size_t(y) * size + x] = static_cast<std::uint8_t>(ink);
    };
    const int shore = pick(size), slope = pick(5) - 2;
    for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
        const int d = x + slope * y / 3 - shore;
        put(x, y, d < 0 ? 0 : d == 0 ? 1 : d < size / 3 ? 2 : 3);
    }
    for (int i = 0; i < size / 3; ++i) {
        const int ink = 1 + pick(6), length = 3 + pick(size / 2), dx = pick(7) - 3, dy = pick(7) - 3;
        const int x = pick(size), y = pick(size), wide = 1 + pick(2);
        for (int s = 0; s < length; ++s) for (int w = 0; w < wide; ++w) put(x + s * dx / 3 + w, y + s * dy / 3, ink);
    }
    for (int i = 0; i < size * size / 60; ++i) put(pick(size), pick(size), pick(7));
    if (seed % 3 == 0) {
        const int x = pick(size), y = pick(size);
        for (int j = 0; j < size / 5; ++j) for (int i = 0; i < size / 5; ++i) put(x + i, y + j, 7);
    }
    sheet.enlarge();
    return sheet;
}

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

Dataset inMemory(const Sheet& sheet) {
    registerGdalDrivers();
    Dataset dataset(GetGDALDriverManager()->GetDriverByName("MEM")->Create("", sheet.width, sheet.height, 1,
                                                                          GDT_Byte, nullptr), GDALClose);
    require(dataset && dataset->GetRasterBand(1)->RasterIO(GF_Write, 0, 0, sheet.width, sheet.height,
        const_cast<std::uint8_t*>(sheet.ink.data()), sheet.width, sheet.height, GDT_Byte, 0, 0) == CE_None,
        "Cannot store the synthetic sheet");
    return dataset;
}

void testFilterReference() {
    // An exact scale, or a sheet scanned or drawn at a slight angle.
    constexpr std::array scales{0.13, 1.0 / 3, 0.47, 0.62, 0.79, 1.0, 1.3, 1.9, 2.7, 4.3, 7.0};
    constexpr int size = 9;
    std::size_t compared = 0, ties = 0;
    for (unsigned seed = 0; seed < 6; ++seed) {
        const auto sheet = drawing(seed, 96);
        const auto dataset = inMemory(sheet);
        for (std::size_t s = 0; s < scales.size(); ++s) for (const double turn : {0.0, 1e-9, 0.036, -0.4}) {
            const auto scale = scales[s];
            // The guide of a rotated footprint needs room within the sheet.
            if (scale > 6 && turn != 0) continue;
            const auto cosine = scale * std::cos(turn), sine = scale * std::sin(turn);
            const Point middle{48 + 0.37 * (seed + 1), 48 - 0.29 * (s + 1)};
            const Grid grid = [=](double x, double y) {
                const auto u = x - size / 2.0, v = y - size / 2.0;
                return Point{middle.x + cosine * u + sine * v, middle.y - sine * u + cosine * v};
            };
            const Shape open{{-3, -3}, {size + 3, -3}, {size + 3, size + 3}, {-3, size + 3}};
            const Shape notched{{0.3, 0.2}, {7.6, 1.1}, {5.2, 4.4}, {8.7, 8.3}, {2.1, 6.5}};
            const auto& ring = (seed + s) % 4 == 3 ? notched : open;
            for (const auto mode : {RasterScaling::smooth, RasterScaling::detail}) {
                std::vector<Point> nodes;
                for (int y = -1; y <= size + 1; ++y) for (int x = -1; x <= size + 1; ++x) nodes.push_back(grid(x, y));
                Raster output{{}, size, size, std::vector<std::uint8_t>(size * size * 4)};
                bsb::Scanlines lines(*dataset->GetRasterBand(1));
                bsb::FilterBatch serial(nullptr);
                require(bsb::filterStrip(lines, sheet.palette, std::move(nodes), ring, output, 0, size, mode, {}, {},
                                         serial), "The filter rejected a synthetic footprint");
                for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
                    const auto expected = reference(sheet, grid, ring, mode, x, y);
                    for (int c = 0; c < 4; ++c) {
                        const int actual = output.rgba[4 * (y * size + x) + c];
                        // Another order of the sum can round an exact tie the other way.
                        const int difference = std::abs(actual - expected[c]);
                        ties += difference == 1;
                        if (difference <= 1) continue;
                        std::ostringstream text;
                        text << "Filtered pixel " << x << ',' << y << " channel " << c << " is " << actual
                             << " instead of " << int(expected[c]) << " at scale " << scale << ", angle " << turn
                             << ", drawing " << seed << (mode == RasterScaling::detail ? ", detail" : ", smooth");
                        throw std::runtime_error(text.str());
                    }
                    ++compared;
                }
            }
        }
    }
    require(compared > 35'000, "The filter comparison skipped its footprints");
    require(ties < compared / 500, "The filter rounds differently in " + std::to_string(ties) + " channels");
}

// ---------------------------------------------------------------------------

struct Layout {
    int firstMarker{1};
    int brokenIndex{-1};
    std::string projection{"MERCATOR"};
    double skew{};
};

// Encode runs of any length, including those that end a row early or late.
void writeSheet(const fs::path& path, const Sheet& sheet, const Layout& layout = {}) {
    std::ofstream output(path, std::ios::binary);
    output << "VER/3.0\r\nBSB/NA=Reference chart,NU=7,RA=" << sheet.width << ',' << sheet.height << ",DU=200\r\n"
              "KNP/SC=10000,GD=WGS 84,PR=" << layout.projection << ",PP=0.0,PI=1,SK=0.0\r\n"
              "CED/SE=1,RE=1,ED=01/05/2022\r\nOST/1\r\nIFM/3\r\n";
    for (int i = 0; i < 7; ++i) {
        const auto p = sheet.palette[i];
        output << "RGB/" << i + 1 << ',' << int(p[0]) << ',' << int(p[1]) << ',' << int(p[2]) << "\r\n";
    }
    // Rows run south in Mercator metres; 0.02 degrees at the equator.
    const auto latitude = [&](double y) {
        return std::atan(std::sinh((0.01 - 0.02 * y / sheet.height) * std::numbers::pi / 180)) * 180 / std::numbers::pi;
    };
    output.precision(15);
    int n = 0;
    for (const auto& [x, y] : {std::pair{0, 0}, {sheet.width, 0}, {sheet.width, sheet.height}, {0, sheet.height}}) {
        output << "REF/" << ++n << ',' << x << ',' << y << ',' << latitude(y + layout.skew * x) << ','
               << -40 + 0.02 * (x - layout.skew * y) / sheet.width << "\r\n";
    }
    output << "PLY/1,0.0099,-39.9999\r\nPLY/2,0.0099,-39.9801\r\nPLY/3,-0.0099,-39.9801\r\nPLY/4,-0.0099,-39.9999\r\n";
    output.write("\x1a\x00\x03", 3);
    std::vector<std::uint32_t> offsets;
    const auto number = [&](unsigned value, unsigned first, unsigned bits) {
        // Seven bits per byte, most significant first, below the color.
        std::vector<std::uint8_t> bytes;
        while (value >= (1U << bits)) {
            bytes.push_back(value & 0x7f);
            value >>= 7;
        }
        bytes.push_back(static_cast<std::uint8_t>(first | value));
        for (std::size_t i = bytes.size(); i--;) output.put(static_cast<char>(bytes[i] | (i ? 0x80 : 0)));
    };
    for (int y = 0; y < sheet.height; ++y) {
        offsets.push_back(static_cast<std::uint32_t>(output.tellp()));
        number(static_cast<unsigned>(y + layout.firstMarker), 0, 7);
        const auto* row = &sheet.ink[std::size_t(y) * sheet.width];
        for (int x = 0; x < sheet.width;) {
            int end = x + 1;
            while (end < sheet.width && row[end] == row[x]) ++end;
            number(static_cast<unsigned>(end - x - 1), (row[x] + 1U) << 4, 4);
            x = end;
        }
        output.put('\0');
    }
    const auto table = static_cast<std::uint32_t>(output.tellp());
    if (layout.brokenIndex >= 0) offsets[layout.brokenIndex] += 2;
    offsets.push_back(table);
    for (const auto value : offsets) {
        for (int shift = 24; shift >= 0; shift -= 8) output.put(static_cast<char>(value >> shift));
    }
    require(static_cast<bool>(output), "Cannot write the synthetic sheet");
}

std::uint64_t headerEnd(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(input)), {});
    return text.find(std::string_view("\x1a\0", 2));
}

Sheet wideDrawing(unsigned seed) {
    // Runs longer than 128 and 2048 samples take two and three bytes.
    std::mt19937 random(seed);
    auto sheet = drawing(seed + 1, 96);
    Sheet wide(9000, 300);
    wide.palette = sheet.palette;
    for (int y = 0; y < wide.height; ++y) for (int x = 0; x < wide.width;) {
        const int limit = std::array{2, 20, 300, 5000}[random() % 4];
        const int end = std::min(wide.width, x + 1 + static_cast<int>(random() % limit));
        const auto ink = static_cast<std::uint8_t>(random() % 7);
        for (; x < end; ++x) wide.ink[std::size_t(y) * wide.width + x] = ink;
    }
    return wide;
}

void testRowDecoder() {
    const Scratch scratch;
    const auto path = scratch.path / "rows.KAP";
    const auto sheet = wideDrawing(5);
    writeSheet(path, sheet);
    const auto terminator = headerEnd(path);
    auto rows = bsb::RowFile::open(path, terminator, sheet.width, sheet.height);
    require(rows && rows->columns() == sheet.width && rows->rows() == sheet.height, "A regular row index was refused");
    registerGdalDrivers();
    const Dataset dataset(GDALDataset::Open(path.c_str(), GDAL_OF_RASTER), GDALClose);
    require(dataset != nullptr, "GDAL cannot open the synthetic sheet");
    std::mt19937 random(11);
    std::vector<std::uint8_t> line(sheet.width), expected(sheet.width);
    for (int i = 0; i < 600; ++i) {
        // Mostly downward, as a page is read, with jumps back.
        const int y = i < 300 ? i : static_cast<int>(random() % sheet.height);
        const int begin = i % 5 ? static_cast<int>(random() % sheet.width) : 0;
        const int end = i % 7 ? begin + 1 + static_cast<int>(random() % (sheet.width - begin)) : sheet.width;
        line.assign(sheet.width, 0xee);
        rows->decode(y, begin, end, line.data());
        const auto* source = &sheet.ink[std::size_t(y) * sheet.width];
        require(std::equal(source + begin, source + end, line.begin()), "A partial row differs from its source");
        require(std::all_of(line.begin() + (end - begin), line.end(), [](auto v) { return v == 0xee; }),
                "A partial row wrote beyond its columns");
        require(dataset->GetRasterBand(1)->ReadBlock(0, y, expected.data()) == CE_None &&
                std::equal(expected.begin() + begin, expected.begin() + end, line.begin()),
                "A decoded row differs from the BSB driver");
    }
    // The header announces a row that the file lacks. Leave it to the driver.
    rows = bsb::RowFile::open(path, terminator, sheet.width, sheet.height + 1);
    bool refused = !rows;
    try {
        if (rows) rows->decode(sheet.height, 0, 1, line.data());
    } catch (const bsb::IrregularRow&) {
        refused = true;
    }
    require(refused, "A missing row was decoded");
    require(!bsb::RowFile::open(path, terminator, sheet.width, sheet.height + 40),
            "An index of another length was accepted");
    fs::resize_file(path, fs::file_size(path) - 5);
    require(!bsb::RowFile::open(path, terminator, sheet.width, sheet.height), "A truncated index was accepted");
}

Bounds windowBounds(const BsbChart& chart, double zoom) {
    const auto envelope = chart.metadata().coverage.envelope;
    const auto a = mercator(envelope.west, envelope.south), b = mercator(envelope.east, envelope.north);
    const auto x = (a.x + b.x) / 2, y = (a.y + b.y) / 2, w = (b.x - a.x) / 2 / zoom, h = (b.y - a.y) / 2 / zoom;
    return {x - w, y - h, x + w, y + h};
}

// A sheet that the direct reader cannot follow must look the same.
void testIrregularSheets() {
    const Scratch scratch;
    auto sheet = drawing(2, 240);
    std::ranges::replace(sheet.ink, std::uint8_t{7}, std::uint8_t{0});
    const auto render = [&](const char* name, const Layout& layout) {
        const auto path = scratch.path / name;
        writeSheet(path, sheet, layout);
        const auto chart = BsbChart::open(path);
        std::vector<std::vector<std::uint8_t>> views;
        for (const double zoom : {0.8, 4.0}) for (const auto mode : {RasterScaling::original, RasterScaling::detail}) {
            const auto window = chart->readWindow(windowBounds(*chart, zoom), 200, 200, {}, mode);
            require(window.has_value(), std::string("No window of ") + name);
            views.push_back(window->raster.rgba);
        }
        return views;
    };
    const auto expected = render("regular.KAP", {});
    require(render("from-zero.KAP", {.firstMarker = 0}) == expected, "Rows numbered from zero changed the chart");
    // The driver finds this row by scanning from its neighbor.
    require(render("index.KAP", {.brokenIndex = 120}) == expected, "A bad row offset changed the chart");
}

void testProjection() {
    const Scratch scratch;
    const auto sheet = drawing(4, 240);
    for (const double skew : {0.0, 0.03}) {
        const auto path = scratch.path / "projection.KAP";
        writeSheet(path, sheet, {.skew = skew});
        registerGdalDrivers();
        const Dataset dataset(GDALDataset::Open(path.c_str(), GDAL_OF_RASTER), GDALClose);
        require(dataset != nullptr, "GDAL cannot open the calibrated sheet");
        std::vector<bsb::Reference> references;
        std::ifstream input(path, std::ios::binary);
        for (std::string line; std::getline(input, line) && !line.starts_with("PLY");) {
            bsb::Reference r{};
            int n;
            if (std::sscanf(line.c_str(), "REF/%d,%lf,%lf,%lf,%lf", &n, &r.column, &r.row, &r.latitude,
                            &r.longitude) == 5) references.push_back(r);
        }
        const auto direct = bsb::mercatorProjection(references);
        const auto driver = bsb::datasetProjection(*dataset);
        require(references.size() == 4 && direct && driver, "The sheet was not calibrated");
        require(direct->separable() == (skew == 0), "A tilted sheet was taken for an upright one, or the reverse");
        require(std::abs(direct->minimumMetresPerPixel() / driver->minimumMetresPerPixel() - 1) < 1e-6,
                "The sampling floor depends on the decoder");
        const auto a = mercator(-40.0, -0.01), b = mercator(-39.98, 0.01);
        for (int row = 0; row <= 20; ++row) {
            std::array<double, 33> x{}, y{}, u{}, v{};
            std::array<int, 33> first{}, second{};
            for (std::size_t i = 0; i < x.size(); ++i) {
                x[i] = u[i] = std::lerp(a.x, b.x, i / 32.0);
                y[i] = v[i] = std::lerp(a.y, b.y, row / 20.0);
            }
            require(direct->scanline(x, y, first) && driver->scanline(u, v, second), "A scanline failed to project");
            for (std::size_t i = 0; i < x.size(); ++i) {
                require(first[i] && second[i] && std::abs(x[i] - u[i]) < 1e-5 && std::abs(y[i] - v[i]) < 1e-5,
                        "The closed-form projection differs from GDAL");
            }
        }
    }
}

// Every store shard has a limit on its entries. Drop the oldest one, and
// leftovers of an interrupted write, when another tile needs the place.
void testShardLimit() {
    const Scratch scratch;
    constexpr unsigned edge = 34;
    const Bounds interior{0, 0, 32, 32}, padded{-1, -1, 33, 33};
    const RasterTileKey key{scratch.path / "generation" / std::string(64, 'a'), 3, 1, 1};
    const auto store = [&] {
        RasterTileCache cache(scratch.path);
        cache.remember(key, std::make_shared<ChartRasterTile>(ChartRasterTile{
            {padded, edge, edge, std::vector<std::uint8_t>(edge * edge * 4, 9)}, interior, {}, false}));
        return cache.flushWrites();
    };
    const auto tiles = [&] {
        std::vector<fs::path> found;
        for (const auto& entry : fs::recursive_directory_iterator(scratch.path)) {
            if (entry.path().extension() == ".tile") found.push_back(entry.path());
        }
        return found;
    };
    require(store() && tiles().size() == 1, "A tile was not stored");
    const auto shard = tiles().front().parent_path();
    fs::remove(tiles().front());
    const auto now = fs::file_time_type::clock::now();
    std::vector<fs::path> others;
    for (int i = 0; i < 192; ++i) {
        auto name = std::to_string(i);
        name = std::string(64 - name.size(), '0') + name + ".tile";
        others.push_back(shard / name);
        std::ofstream(others.back()) << "tile";
        // Not in the order of their names.
        fs::last_write_time(others.back(), now - std::chrono::hours(1 + (i + 60) % 192));
    }
    const auto leftover = shard / ".chart-cache-abandoned";
    std::ofstream(leftover) << "partial";
    require(store(), "A full shard rejected a tile");
    const auto kept = tiles();
    require(kept.size() == 192 && !fs::exists(others[131]) && fs::exists(others[130]) && fs::exists(others[132]) &&
            !fs::exists(leftover), "A full shard did not replace its oldest tile");
}

// Between two walks of the cache the writer counts the bytes it adds. It must
// still report them and trim as soon as the budget is spent.
void testQuotaCount() {
    const Scratch scratch;
    constexpr unsigned edge = 34;
    const Bounds interior{0, 0, 32, 32}, padded{-1, -1, 33, 33};
    std::mt19937 random(3);
    std::vector<std::uint8_t> noise(edge * edge * 4);
    std::ranges::generate(noise, [&] { return static_cast<std::uint8_t>(random()); });
    const auto usage = [&] {
        std::uintmax_t bytes = 0;
        for (const auto& entry : fs::recursive_directory_iterator(scratch.path)) {
            if (entry.is_regular_file()) bytes += entry.file_size();
        }
        return bytes;
    };
    // Each incompressible tile takes about 4.8 kB.
    const ResourceManager resources({.diskBytes = 12'000});
    RasterTileCache cache(scratch.path, &resources);
    for (int x = 0; x < 5; ++x) {
        const RasterTileKey key{scratch.path / "generation" / std::string(64, 'a'), 3, x, 1};
        cache.remember(key, std::make_shared<ChartRasterTile>(ChartRasterTile{
            {padded, edge, edge, noise}, interior, {}, false}));
        require(cache.flushWrites() && resources.snapshot().observedDiskBytes == usage(),
                "The size of the cache was not updated");
        require(usage() > (x ? 8'000U : 4'000U) && usage() <= 12'000, "The cache ignored its disk budget");
    }
}

} // namespace

int main() try {
    testFilterReference();
    testRowDecoder();
    testIrregularSheets();
    testProjection();
    testShardLimit();
    testQuotaCount();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
