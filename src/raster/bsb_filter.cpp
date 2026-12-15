/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_filter.hpp"
#include "third_party/xbrz/xbrz.h"

#include <gdal_priv.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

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
                result.points.at(result.size++) = {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)};
            }
            if (db >= 0) result.points.at(result.size++) = b;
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
    std::span<const std::uint8_t> indices;

    std::vector<Pixel> enlarged;

    Pixel at(int u, int v) const {
        if (!enlarged.empty()) return enlarged[(v - y) * width + u - x];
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
        // Equal half-code values can fall on either side of a rounding
        // tie when adjacent tiles accumulate a slightly different area.
        const auto byte = [](double v) {
            constexpr double roundingTolerance = 1e-7;
            return static_cast<std::uint8_t>(std::clamp(v + 0.5 + roundingTolerance, 0.0, 255.0));
        };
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

// Weber et al., Rapid, Detail-Preserving Image Downscaling (2016).
// Keep the area estimate (and especially coverage) independent of contrast.
// Interpolate the exponent table instead of evaluating pow for each tap.
double ramp(double from, double to, double x) {
    const auto t = std::clamp((x - from) / (to - from), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

double strength(double footprint) {
    return ramp(1.1, 1.85, footprint) * (0.30 - 0.15 * ramp(2.9, 5.3, footprint)) *
           (1.0 - ramp(6, 12, footprint));
}

struct Contrast {
    double r, g, b;
    unsigned index;
    double fraction;

    double weight(Pixel p) const {
        static const auto table = [] {
            std::array<std::array<float, 443>, 31> values;
            for (unsigned i = 0; i < values.size(); ++i) {
                for (unsigned j = 0; j < values[i].size(); ++j) {
                    values[i][j] = std::pow(std::max(1U, j), i * 0.01);
                }
            }
            return values;
        }();
        const auto dr = p[0] - r, dg = p[1] - g, db = p[2] - b;
        const auto d = static_cast<unsigned>(std::sqrt(dr * dr + dg * dg + db * db) + 0.5);
        return std::lerp(double(table[index][d]), double(table[index + 1][d]), fraction);
    }
};

Contrast guide(const Pixel* center, int pitch, double exponent) {
    Sum sum;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            sum.add(center[y * pitch + x], (x == 0 ? 2 : 1) * (y == 0 ? 2 : 1));
        }
    }
    const auto index = std::min(29U, static_cast<unsigned>(100 * exponent));
    return {sum.r / sum.mass, sum.g / sum.mass, sum.b / sum.mass, index, exponent * 100 - index};
}

bool dark(Pixel pixel) {
    return pixel[0] < 128 && pixel[1] < 128 && pixel[2] < 128;
}

// Test the 8-connected foreground and 4-connected background around a
// possible change. Count only components that touch the central point.
constexpr bool simple(unsigned mask) {
    const auto components = [](unsigned bits, bool diagonal) {
        unsigned count = 0;
        const unsigned adjacent = diagonal ? 0x1ef : 0x0aa;
        while (bits & adjacent) {
            unsigned group = (bits & adjacent) & -(bits & adjacent);
            for (;;) {
                const auto horizontal = [](unsigned set) {
                    return ((set & 0x1b6) >> 1) | ((set & 0x0db) << 1);
                };
                auto step = group | (group >> 3) | (group << 3);
                step |= horizontal(diagonal ? step : group);
                step &= bits;
                if (step == group) break;
                group = step;
            }
            bits &= ~group;
            ++count;
        }
        return count;
    };
    const auto ink = (mask & 15) | ((mask & 240) << 1);
    return components(ink, true) == 1 && components(0x1ef ^ ink, false) == 1;
}

constexpr auto simplePoints = [] {
    std::array<bool, 256> table{};
    for (unsigned i = 0; i < table.size(); ++i) table[i] = simple(i);
    return table;
}();
static_assert(std::ranges::count(simplePoints, true) == 116);

// Limit the effect of two successive filters (this one and Vulkan's
// bilinear sampler) on narrow marks. Anchor the core of each source pixel,
// then release its edges smoothly. Keep weak ink near the threshold.
double originalWeight(const Patch& patch, Point center, Pixel& original) {
    const int u = int(std::floor(center.x)), v = int(std::floor(center.y));
    const auto left = u - (center.x < u + 0.5);
    const auto top = v - (center.y < v + 0.5);
    if (left * 3 < patch.x || (left + 2) * 3 > patch.x + patch.width ||
        top * 3 < patch.y || (top + 2) * 3 > patch.y + patch.height) return 0;
    const auto source = [&](int x, int y) { return patch.at(x * 3 + 1, y * 3 + 1); };
    original = source(u, v);
    const auto a = source(left, top), b = source(left + 1, top);
    const auto c = source(left, top + 1), d = source(left + 1, top + 1);
    if (a[3] != 255 || b[3] != 255 || c[3] != 255 || d[3] != 255) return 0;
    for (const auto p : {a, b, c, d}) {
        const auto level = std::max({p[0], p[1], p[2]});
        if (level >= 80 && level <= 176) return 0.75;
    }
    const double r = std::max(std::abs(center.x - u - 0.5), std::abs(center.y - v - 0.5));
    return 0.75 * (1 - ramp(0.16, 0.32, r));
}

bool canChange(const Pixel* center, int pitch) {
    unsigned mask = 0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            if (x || y) mask = mask * 2 + dark(center[y * pitch + x]);
        }
    }
    return simplePoints[mask];
}

// Smooth one 3x3 block, using the unchanged indexed pixels for direction.
template<class Source>
void smoothBlock(Source source, int x, int y, Pixel* block, int pitch) {
    const auto center = source(x, y);
    if (center[3] != 255) return;
    // Most of a chart is solid paper or solid ink.
    if (center == source(x - 1, y) && center == source(x + 1, y)) return;
    if (center == source(x, y - 1) && center == source(x, y + 1)) return;

    struct Proposal {
        unsigned weight{};
        Pixel color{};
    };
    std::array<Proposal, 9> changes{};
    for (const int dy : {-1, 1}) for (const int dx : {-1, 1}) {
        auto ink = source(x + dx, y);
        if (ink == center || ink[3] != 255) continue;
        const auto other = source(x, y + dy);
        // A contour or a dotted ring can straddle two pale fills. Use
        // the actual diagonal fill there. Never mix two competing inks.
        if (ink != other) {
            if (!dark(center) || other[3] != 255) continue;
            const auto paper = [](Pixel p) { return std::min({p[0], p[1], p[2]}) >= 144; };
            if (!paper(ink) || !paper(other)) continue;
            const auto diagonal = source(x + dx, y + dy);
            if (diagonal != ink && diagonal != other) continue;
            ink = diagonal;
        }
        const auto inside = [&](int i, int j) { return source(x + i * dx, y + j * dy) == center; };
        // At a checkerboard junction preserve the dark diagonal.
        const bool saddle = inside(1, 1);
        if (saddle && dark(center)) continue;
        // Trace the two sides of this step for up to three pixels.
        // A long horizontal run spreads the correction across a row.
        // A vertical run uses the same weights down a column.
        const bool alongX = inside(-1, 0);
        const bool alongY = inside(0, -1);
        const bool flat = alongX && !inside(-1, 1);
        const bool steep = alongY && !inside(1, -1);
        const bool tip = !alongX && !alongY && !saddle;
        const bool longRun = (flat && inside(-2, 0) && !inside(-2, 1)) ||
                             (steep && inside(0, -2) && !inside(1, -2));
        // Coverage in sixteenths. Where two ramps reach the same
        // subpixel use the stronger one once. Never move the center.
        const auto propose = [&](int u, int v, unsigned weight) {
            auto& target = changes[4 + 3 * dy * v + dx * u];
            if (weight > target.weight) target = {weight, ink};
        };
        if (tip) {
            propose(1, 1, inside(1, -1) && inside(-1, 1) ? 14 : 7);
        } else if (flat && steep) {
            propose(1, 1, 12);
        } else {
            propose(1, 1, 16);
            propose(0, 1, flat ? (longRun ? 13 : 10) : 2);
            propose(1, 0, steep ? (longRun ? 13 : 10) : 2);
            if (flat) propose(-1, 1, longRun ? 7 : 3);
            if (steep) propose(1, -1, longRun ? 7 : 3);
        }
    }

    for (int i = 0; i < 9; ++i) {
        const auto& [weight, color] = changes[i];
        if (!weight) continue;
        auto& p = block[(i / 3) * pitch + i % 3];
        Pixel proposal = center;
        for (unsigned c = 0; c < 3; ++c) {
            proposal[c] = ((16 - weight) * center[c] + weight * color[c] + 8) / 16;
        }
        if (dark(proposal) == dark(p) || canChange(&p, pitch)) p = proposal;
    }
}

// Soften only stair steps in the reconstructed grid. Keep straight
// interiors, source centers, cutouts and the tested binary mask intact.
// One saved row prevents feedback from already filtered neighbors.
bool softenSteps(std::span<Pixel> pixels, int pitch, int height, std::stop_token stop) {
    std::vector<Pixel> previous(pixels.begin(), pixels.begin() + pitch);
    for (int y = 1; y < height - 1; ++y) {
        if (stop.stop_requested()) return false;
        auto* row = pixels.data() + y * pitch;
        Pixel left = *row;
        for (int x = 1; x + 1 < pitch; ++x) {
            auto& p = row[x];
            const auto center = p;
            const auto above = std::exchange(previous[x], center);
            const auto west = std::exchange(left, center);
            if (x % 3 == 1 && y % 3 == 1) continue;
            const auto east = row[x + 1];
            if (west == center && east == center) continue;
            const auto below = row[x + pitch];
            if (above == center && below == center) continue;
            if ((center[3] & west[3] & east[3] & above[3] & below[3]) != 255) continue;
            Pixel q = center;
            for (int c = 0; c < 3; ++c) {
                q[c] = (8 * center[c] + above[c] + below[c] + west[c] + east[c] + 6) / 12;
            }
            if (dark(q) == dark(center)) p = q;
        }
    }
    return true;
}

// xBRZ accepts packed ARGB. Use its unbuffered path to avoid the 64 MiB
// process-wide color table. Only this strip and its apron are expanded.
struct XbrzPatch {
    std::vector<std::uint32_t> pixels;
    bool opaque{true};

    bool prepare(const Patch& source, ResourceReservation& work, std::stop_token stop) {
        const auto count = source.indices.size();
        if (count * 9 > (1U << 20) || !work.tryGrow(count * 10 * sizeof(std::uint32_t))) {
            throw ResourcePressure("BSB xBRZ patch exceeds available memory");
        }
        std::vector<std::uint32_t> input(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto p = source.palette[source.indices[i]];
            opaque &= p[3] == 255;
            input[i] = (std::uint32_t(p[3]) << 24) | (p[0] << 16) | (p[1] << 8) | p[2];
        }
        pixels.resize(count * 9);
        // Tuned study values for luminance, color tolerance, center bias,
        // dominant direction and steepness. Slices share one source grid.
        constexpr xbrz::ScalerCfg settings{1, 60, 6, 2.5, 4};
        constexpr int slice = 16;
        for (int y = 0; y < source.height; y += slice) {
            if (stop.stop_requested()) return false;
            xbrz::scale(3, input.data(), pixels.data(), source.width, source.height,
                        xbrz::ColorFormat::ARGB_UNBUFFERED, settings, y, std::min(y + slice, source.height));
        }
        return true;
    }

    // The study samples the 3x grid bilinearly at projected texel centers.
    // Leave transparent edges to the original area and coverage integrator.
    bool sample(const Patch& source, const Footprint& cell, double mass, Sum& sum) const {
        // At fractional zoom a transparent sliver can fall outside all
        // four bilinear taps. Check the actual extent before using them.
        const auto [left, right] = std::minmax({cell.nw.x, cell.ne.x, cell.se.x, cell.sw.x});
        const auto [top, bottom] = std::minmax({cell.nw.y, cell.ne.y, cell.se.y, cell.sw.y});
        if (left < source.x || right > source.x + source.width ||
            top < source.y || bottom > source.y + source.height) return false;
        if (!opaque) {
            for (int j = int(top); j < bottom; ++j) {
                for (int i = int(left); i < right; ++i) {
                    if (source.at(i, j)[3] != 255) return false;
                }
            }
        }
        const auto center = cell.interpolate(0.5, 0.5);
        const double u = (center.x - source.x) * 3 - 0.5;
        const double v = (center.y - source.y) * 3 - 0.5;
        const int x = int(std::floor(u)), y = int(std::floor(v));
        const int pitch = 3 * source.width;
        if (x < 0 || y < 0 || x + 1 >= pitch || y + 1 >= 3 * source.height) return false;
        const auto* p = pixels.data() + y * pitch + x;
        if (((p[0] & p[1] & p[pitch] & p[pitch + 1]) >> 24) != 255) return false;
        const auto add = [&](std::uint32_t color, double weight) {
            sum.add({std::uint8_t(color >> 16), std::uint8_t(color >> 8), std::uint8_t(color), 255},
                    mass * weight);
        };
        const double dx = u - x, dy = v - y;
        add(p[0], (1 - dx) * (1 - dy));
        add(p[1], dx * (1 - dy));
        add(p[pitch], (1 - dx) * dy);
        add(p[pitch + 1], dx * dy);
        return true;
    }
};

bool enlarge(Patch& patch, ResourceReservation& work, std::stop_token stop) {
    const auto count = 9 * patch.indices.size();
    const int pitch = patch.width * 3;
    if (count > (1U << 20) || !work.tryGrow((count + pitch) * sizeof(Pixel))) {
        throw ResourcePressure("BSB enlargement exceeds available memory");
    }
    patch.enlarged.resize(count);
    const auto source = [&](int x, int y) { return patch.palette[patch.indices[y * patch.width + x]]; };
    for (int y = 0; y < patch.height; ++y) {
        if (stop.stop_requested()) return false;
        for (int x = 0; x < patch.width; ++x) {
            const auto center = source(x, y);
            for (int i = 0; i < 3; ++i) {
                std::fill_n(&patch.enlarged[(y * 3 + i) * pitch + x * 3], 3, center);
            }
        }
    }
    // Four independent sets of non-touching blocks. Phase is absolute
    // in source space so adjacent tiles see the same connectivity tests.
    for (int row = 0; row < 2; ++row) for (int col = 0; col < 2; ++col) {
        for (int y = 2 + ((row + patch.y) & 1); y + 2 < patch.height; y += 2) {
            if (stop.stop_requested()) return false;
            for (int x = 2 + ((col + patch.x) & 1); x + 2 < patch.width; x += 2) {
                smoothBlock(source, x, y, &patch.enlarged[3 * y * pitch + 3 * x], pitch);
            }
        }
    }
    if (!softenSteps(patch.enlarged, pitch, 3 * patch.height, stop)) return false;
    patch.x *= 3;
    patch.y *= 3;
    patch.width *= 3;
    patch.height *= 3;
    return true;
}

} // namespace

bool filterStrip(GDALRasterBand& band, const Palette& palette, std::span<const Point> grid,
                 std::span<const Point> cutline, Raster& output, unsigned first, unsigned rows,
                 RasterScaling scaling, ResourceReservation& work, std::stop_token stop) {
    Bounds extent;
    for (auto p : grid) extent.include(p);
    const auto limit = [](double value, int end) { return int(std::clamp(value, 0.0, double(end))); };
    // Two pixels for run direction, up to three neighboring block
    // dependencies across the four passes and one for the final stencil.
    constexpr int margin = 6;
    const int x0 = limit(std::floor(extent.west) - margin, band.GetXSize());
    const int y0 = limit(std::floor(extent.south) - margin, band.GetYSize());
    const int x1 = limit(std::ceil(extent.east) + margin, band.GetXSize());
    const int y1 = limit(std::ceil(extent.north) + margin, band.GetYSize());
    if (x1 <= x0 || y1 <= y0) return true;
    const auto stride = output.width + 3;
    const auto pitch = output.width + 2;
    const auto pixels = std::size_t(x1 - x0) * (y1 - y0);
    const auto bytes = pixels + band.GetXSize() + pitch * sizeof(Sum) +
        (cutline.size() + 2) * (sizeof(Edge) + sizeof(double));
    if (pixels > (4U << 20) || !work.tryGrow(bytes)) {
        throw ResourcePressure("BSB filter patch exceeds available memory");
    }

    std::vector<std::uint8_t> indices(pixels);
    const Patch source{palette, x0, y0, x1 - x0, y1 - y0, indices, {}};
    std::vector<std::uint8_t> scanline(band.GetXSize());
    for (int y = y0; y < y1; ++y) {
        if (stop.stop_requested()) return false;
        if (band.ReadBlock(0, y, scanline.data()) != CE_None) {
            throw std::runtime_error("Cannot decode a BSB panel scanline");
        }
        std::copy_n(scanline.data() + x0, source.width, indices.data() + (y - y0) * source.width);
    }

    Cutline mask;
    mask.breaks.reserve(cutline.size() + 2);
    mask.crossings.reserve(cutline.size());
    std::vector<Sum> sums(pitch);
    const auto footprint = [&](int x, int y) {
        const auto i = (y + 1 - first) * stride + (x + 1);
        return Footprint{grid[i], grid[i + 1], grid[i + 1 + stride], grid[i + stride]};
    };
    // Compute the contrast guide only on reduction. Its extra row and
    // column at each edge make it independent of strip and tile boundaries.
    const auto cellScale = [&](int x, int y) { return std::sqrt(footprint(x, y).area()); };
    const bool useXbrz = scaling == RasterScaling::xbrz;
    const bool weightDetail = scaling == RasterScaling::detail || useXbrz;
    bool magnify = false, detail = false;
    for (int y = int(first); y < int(first + rows); ++y) {
        for (int x = 0; x < int(output.width); ++x) {
            const auto scale = cellScale(x, y);
            magnify |= scale < 0.8;
            detail |= weightDetail && scale > 1.1 && scale < 12;
        }
    }
    const auto count = detail ? (rows + 2) * pitch : 0;
    if (!work.tryGrow(count * sizeof(Pixel))) throw ResourcePressure("BSB contrast guide exceeds available memory");
    std::vector<Pixel> averages(count);
    // One skewed strip may cross a scale threshold. A neighboring
    // magnified footprint must not change the samples for a reduced one.
    auto expanded = source;
    XbrzPatch xbrzPatch;
    if (magnify) {
        if (useXbrz) {
            if (!xbrzPatch.prepare(source, work, stop)) return false;
        } else if (!enlarge(expanded, work, stop)) {
            return false;
        }
    }

    const auto render = [&](int y, bool guideOnly) {
        std::ranges::fill(sums, Sum{});
        mask.visit(cutline, y, output.width, [&](int x, Polygon* part) {
            auto cell = footprint(x, y);
            const auto area = cell.area();
            if (part) {
                for (unsigned i = 0; i < part->size; ++i) {
                    auto& p = part->points[i];
                    p = cell.interpolate(p.x - x, p.y - y);
                }
            }
            auto& sum = sums[x + 1];
            if (magnify && !guideOnly && !part && area < 0.8 * 0.8) {
                const auto blend = 1 - ramp(0.50, 0.80, std::sqrt(area));
                if (useXbrz) {
                    const auto ratio = xbrzPatch.sample(source, cell, area * blend, sum) ? blend : 0.0;
                    if (ratio < 1) {
                        integrate(source, cell, nullptr, [&](int u, int v, double weight) {
                            sum.add(source.at(u, v), weight * (1 - ratio));
                        });
                    }
                    return;
                }
                Pixel original{};
                const auto keep = blend * originalWeight(expanded, cell.interpolate(0.5, 0.5), original);
                if (keep > 0) sum.add(original, keep * area);
                if (keep == 1) return;
                const auto triple = [](Point& p) { p.x *= 3; p.y *= 3; };
                triple(cell.nw);
                triple(cell.ne);
                triple(cell.sw);
                triple(cell.se);
                integrate(expanded, cell, nullptr, [&](int u, int v, double weight) {
                    const auto w = weight * (1 - keep) / 9;
                    if (blend < 1) sum.add(source.at(u / 3, v / 3), w * (1 - blend));
                    sum.add(expanded.at(u, v), w * blend);
                });
            } else if (!guideOnly && detail && !part && x >= 0 && x < int(output.width) &&
                       averages[(y + 1 - first) * pitch + x + 1][3] == 255 && strength(std::sqrt(area)) > 0) {
                const auto contrast = guide(&averages[(y + 1 - first) * pitch + x + 1], pitch, strength(std::sqrt(area)));
                integrate(source, cell, nullptr, [&](int u, int v, double weight) {
                    const auto p = source.at(u, v);
                    sum.add(p, weight, contrast.weight(p));
                });
            } else {
                integrate(source, cell, part, [&](int u, int v, double weight) {
                    sum.add(source.at(u, v), weight);
                });
            }
        });
        const int border = guideOnly ? 1 : 0;
        for (int x = -border; x < int(output.width) + border; ++x) {
            const auto color = sums[x + 1].color(footprint(x, y).area());
            if (guideOnly) averages[(y + 1 - first) * pitch + x + 1] = color;
            else std::ranges::copy(color, output.rgba.data() + (y * output.width + x) * 4);
        }
    };
    if (detail) {
        for (int y = int(first) - 1; y <= int(first + rows); ++y) {
            if (stop.stop_requested()) return false;
            render(y, true);
        }
    }
    for (int y = int(first); y < int(first + rows); ++y) {
        if (stop.stop_requested()) return false;
        render(y, false);
    }
    return true;
}

} // namespace chart::bsb
