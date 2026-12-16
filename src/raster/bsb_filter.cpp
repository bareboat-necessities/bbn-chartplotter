/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_filter.hpp"
#include "scheduler/worker_pool.hpp"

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

// At overzoom most texels fall entirely within a flat fill. All four
// corners and the anchored source center must agree. Skewed footprints,
// coverage boundaries and larger spans still use the full area integral.
bool solid(const Patch& patch, const Footprint& cell, Pixel& color) {
    if (cell.nw.y != cell.ne.y || cell.sw.y != cell.se.y ||
        cell.nw.x != cell.sw.x || cell.ne.x != cell.se.x) return false;
    const int x = int(std::floor(3 * cell.nw.x)), y = int(std::floor(3 * cell.nw.y));
    const int u = int(std::floor(3 * cell.se.x)), v = int(std::floor(3 * cell.se.y));
    if (x < patch.x || y < patch.y || u >= patch.x + patch.width || v >= patch.y + patch.height ||
        u < x || v < y || u > x + 1 || v > y + 1) return false;
    color = patch.at(x, y);
    if (color[3] != 255 || color != patch.at(u, v) || color != patch.at(x, v) || color != patch.at(u, y)) return false;
    const auto p = cell.interpolate(0.5, 0.5);
    return color == patch.at(int(p.x) * 3 + 1, int(p.y) * 3 + 1);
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
            // Two straight edges meeting at a square corner (e.g. a
            // capital L) have no evidence of a continuing slope.
            const bool square = inside(-1, -1) && inside(-2, 0) && inside(0, -2) &&
                !inside(-2, 1) && !inside(1, -2);
            propose(1, 1, square ? 3 : 12);
        } else if ((flat && !inside(1, -1)) || (steep && !inside(-1, 1))) {
            // The stroke ends here. Keep the corners of its cap.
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

// A 5x5 tent softens the remaining stair steps on the 3x grid. Restore
// contrast around the local midpoint without inventing channel extrema.
// Read the saved rows so the result does not depend on traversal direction.
bool softenSteps(std::span<Pixel> pixels, int pitch, int height, std::stop_token stop) {
    if (height < 5 || pitch < 5) return true;
    std::vector<Pixel> rows(5 * pitch);
    std::copy_n(pixels.data(), 4 * pitch, rows.data());
    constexpr std::array weights{1, 2, 3, 2, 1};
    for (int y = 2; y + 2 < height; ++y) {
        if (stop.stop_requested()) return false;
        std::copy_n(&pixels[(y + 2) * pitch], pitch, &rows[((y + 2) % 5) * pitch]);
        std::array<const Pixel*, 5> taps{};
        for (int j = 0; j < 5; ++j) taps[j] = &rows[((y + j - 2) % 5) * pitch];
        for (int x = 2; x + 2 < pitch; ++x) {
            if (x % 3 == 1 && y % 3 == 1) continue;
            const auto center = taps[2][x];
            // A long straight edge has no stair step. Filtering only its
            // sides would vary stroke weight between anchored centers.
            const bool horizontal = taps[2][x - 1] == center && taps[2][x + 1] == center;
            const bool vertical = taps[1][x] == center && taps[3][x] == center;
            if ((horizontal && vertical) ||
                (horizontal && taps[2][x - 2] == center && taps[2][x + 2] == center) ||
                (vertical && taps[0][x] == center && taps[4][x] == center)) continue;
            Pixel lo = center, hi = center;
            std::array<int, 3> sum{};
            for (int j = 0; j < 5; ++j) {
                for (int i = 0; i < 5; ++i) {
                    const auto p = taps[j][x + i - 2];
                    const int weight = weights[i] * weights[j];
                    for (int c = 0; c < 3; ++c) {
                        lo[c] = std::min(lo[c], p[c]);
                        hi[c] = std::max(hi[c], p[c]);
                        sum[c] += weight * p[c];
                    }
                    lo[3] &= p[3];
                }
            }
            if (lo[3] != 255) continue;
            Pixel q = center;
            for (int c = 0; c < 3; ++c) {
                // Twice the tent average minus the midpoint, rounded once.
                const auto value = (4 * sum[c] - 81 * (lo[c] + hi[c]) + 81) / 162;
                q[c] = std::clamp(value, int(lo[c]), int(hi[c]));
            }
            if (dark(q) == dark(center)) pixels[y * pitch + x] = q;
        }
    }
    return true;
}

bool enlarge(Patch& patch, ResourceReservation& work, std::stop_token stop) {
    const auto count = 9 * patch.indices.size();
    const int pitch = patch.width * 3;
    if (count > (1U << 20) || !work.tryGrow((count + 5 * pitch) * sizeof(Pixel))) {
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

// Contrast weighting cannot change a flat, fully covered rectangle.
// Check every palette index inside it, including narrow isolated marks.
bool flatFill(const Patch& patch, const Footprint& cell, Pixel& color) {
    if (cell.nw.y != cell.ne.y || cell.sw.y != cell.se.y ||
        cell.nw.x != cell.sw.x || cell.ne.x != cell.se.x) return false;
    const int left = int(std::floor(cell.nw.x)), right = int(std::ceil(cell.se.x));
    const int top = int(std::floor(cell.nw.y)), bottom = int(std::ceil(cell.se.y));
    if (left < patch.x || top < patch.y || right > patch.x + patch.width || bottom > patch.y + patch.height ||
        left >= right || top >= bottom) return false;
    const auto* row = patch.indices.data() + (top - patch.y) * patch.width + (left - patch.x);
    const auto index = *row;
    color = patch.palette[index];
    if (color[3] != 255) return false;
    for (int y = top; y < bottom; ++y) {
        for (int x = 0; x < right - left; ++x) if (row[x] != index) return false;
        if (y + 1 < bottom) row += patch.width;
    }
    return true;
}

bool renderStrip(const Patch& source, std::span<const Point> grid, std::span<const Point> cutline,
                 Raster& output, unsigned first, unsigned rows, RasterScaling scaling,
                 ResourceReservation& work, std::stop_token stop) {
    const auto stride = output.width + 3;
    const auto pitch = output.width + 2;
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
    const bool weightDetail = scaling == RasterScaling::detail;
    bool magnify = false, detail = false;
    for (int y = int(first); y < int(first + rows); ++y) {
        for (int x = 0; x < int(output.width); ++x) {
            const auto scale = cellScale(x, y);
            magnify |= scale < 0.8;
            detail |= weightDetail && scale > 1.1 && scale < 12;
        }
    }
    const auto count = detail ? (rows + 2) * pitch : 0;
    if (!work.tryGrow(count * (sizeof(Pixel) + 1))) throw ResourcePressure("BSB contrast guide exceeds available memory");
    std::vector<Pixel> averages(count);
    std::vector<std::uint8_t> uniform(count);
    // One skewed strip may cross a scale threshold. A neighboring
    // magnified footprint must not change the samples for a reduced one.
    auto expanded = source;
    if (magnify && !enlarge(expanded, work, stop)) return false;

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
            if (detail && !part && area > 1.0) {
                const auto i = (y + 1 - first) * pitch + x + 1;
                if (guideOnly) uniform[i] = flatFill(source, cell, averages[i]);
                if (uniform[i]) {
                    sum.add(averages[i], area);
                    return;
                }
            }
            if (magnify && !guideOnly && !part && area < 0.8 * 0.8) {
                Pixel original{};
                if (area <= 0.25 && solid(expanded, cell, original)) {
                    sum.add(original, area);
                    return;
                }
                const auto blend = 1 - ramp(0.50, 0.80, std::sqrt(area));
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

} // namespace

std::size_t Scanlines::enable(unsigned width, unsigned height, std::size_t budget, ResourceReservation& memory) {
    // Limit even very large panels to 4 MiB. Do not zero-fill unused rows.
    stride_ = static_cast<int>(std::min(width, 4096U));
    const auto rowBytes = stride_ + sizeof(Slot);
    const auto count = std::min<std::size_t>(height, std::min<std::size_t>(budget, 4U << 20) / rowBytes);
    const auto bytes = count * rowBytes;
    if (!bytes || !memory.tryGrow(bytes, Priority::nearbyChart)) return 0;
    slots_.resize(count);
    pixels_ = std::make_unique_for_overwrite<std::uint8_t[]>(count * stride_);
    return bytes;
}

std::span<const std::uint8_t> Scanlines::read(GDALRasterBand& band, int row, int begin, int end,
                                              std::span<std::uint8_t> scratch) {
    const auto decode = [&] {
        if (band.ReadBlock(0, row, scratch.data()) != CE_None) {
            throw std::runtime_error("Cannot decode a BSB panel scanline");
        }
    };
    if (slots_.empty() || end - begin > stride_) {
        decode();
        return scratch.subspan(begin, end - begin);
    }
    const auto i = row % slots_.size();
    auto& slot = slots_[i];
    auto* pixels = pixels_.get() + i * stride_;
    if (slot.row != row || begin < slot.start || end > slot.start + stride_) {
        decode();
        // Tiles in one band are normally visited west to east. Also keep
        // columns to the left for the filter margin and short reversals.
        const int start = std::clamp(begin - (stride_ - (end - begin)) / 4, 0, band.GetXSize() - stride_);
        std::copy_n(scratch.data() + start, stride_, pixels);
        slot = {row, start};
    }
    return {pixels + (begin - slot.start), static_cast<std::size_t>(end - begin)};
}

FilterBatch::FilterBatch(WorkerPool* pool) : workers_(pool) {
    // Read-ahead must leave capacity for a new camera.
    if (pool && currentJobPriority() <= Priority::visibleChart) {
        limit_ = std::min<std::size_t>(pool->size() - 1, pending_.size());
    }
}

FilterBatch::~FilterBatch() {
    while (count_) {
        auto& job = pending_[--count_];
        if (!workers_->cancelQueued(job.id)) job.result.wait();
    }
}

bool FilterBatch::available() {
    if (!limit_) return false;
    if (count_ == limit_) {
        // Keep working on this thread instead of waiting for a helper.
        if (pending_[0].result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        auto done = std::move(pending_[0]);
        if (--count_) pending_[0] = std::move(pending_[count_]);
        if (!done.result.get()) return false;
    }
    return true;
}

bool FilterBatch::submit(std::packaged_task<bool()> task) {
    auto& job = pending_[count_];
    job.task = std::make_shared<std::packaged_task<bool()>>(std::move(task));
    job.result = job.task->get_future();
    const auto id = workers_->tryPostTracked(currentJobPriority(), [task = job.task] { (*task)(); });
    if (!id) {
        (*job.task)();
        return job.result.get();
    }
    job.id = *id;
    ++count_;
    return true;
}

bool FilterBatch::finish() {
    while (count_) {
        auto job = std::move(pending_[--count_]);
        // A loader is itself a pool job. Never wait for another queued
        // job when every worker may have a chart of its own.
        if (workers_->cancelQueued(job.id)) (*job.task)();
        if (!job.result.get()) return false;
    }
    return true;
}

bool filterStrip(GDALRasterBand& band, const Palette& palette, std::vector<Point> grid,
                 std::span<const Point> cutline, Raster& output, unsigned first, unsigned rows,
                 RasterScaling scaling, ResourceReservation work, std::stop_token stop, Scanlines& lines,
                 FilterBatch& batch) {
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
    const auto pitch = output.width + 2;
    const auto pixels = std::size_t(x1 - x0) * (y1 - y0);
    const auto bytes = pixels + band.GetXSize() + pitch * sizeof(Sum) +
        (cutline.size() + 2) * (sizeof(Edge) + sizeof(double));
    if (pixels > (4U << 20) || !work.tryGrow(bytes)) {
        throw ResourcePressure("BSB filter patch exceeds available memory");
    }

    std::vector<std::uint8_t> indices(pixels);
    std::vector<std::uint8_t> scanline(band.GetXSize());
    for (int y = y0; y < y1; ++y) {
        if (stop.stop_requested()) return false;
        const auto pixels = lines.read(band, y, x0, x1, scanline);
        std::ranges::copy(pixels, indices.data() + (y - y0) * (x1 - x0));
    }

    auto run = [grid = std::move(grid), indices = std::move(indices), work = std::move(work), &palette,
                x0, y0, x1, y1, cutline, &output, first, rows, scaling, stop]() mutable {
        const Patch source{palette, x0, y0, x1 - x0, y1 - y0, indices, {}};
        return renderStrip(source, grid, cutline, output, first, rows, scaling, work, stop);
    };
    if (rows >= 8 && output.width >= 128 && batch.available()) {
        return batch.submit(std::packaged_task<bool()>(std::move(run)));
    }
    return run();
}

} // namespace chart::bsb
