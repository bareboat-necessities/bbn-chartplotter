/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_filter.hpp"
#include "scheduler/worker_pool.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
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

// Baseline amd64 has no rounding instruction, and std::floor is a call.
int floorInt(double v) {
    const int i = static_cast<int>(v);
    return i - (v < i);
}

int ceilInt(double v) {
    const int i = static_cast<int>(v);
    return i + (v > i);
}

// Whole texels, in either source or enlarged pixels.
struct Extent {
    int left, top, right, bottom;

    static Extent of(const Footprint& c) {
        return {floorInt(std::min(std::min(c.nw.x, c.ne.x), std::min(c.se.x, c.sw.x))),
                floorInt(std::min(std::min(c.nw.y, c.ne.y), std::min(c.se.y, c.sw.y))),
                ceilInt(std::max(std::max(c.nw.x, c.ne.x), std::max(c.se.x, c.sw.x))),
                ceilInt(std::max(std::max(c.nw.y, c.ne.y), std::max(c.se.y, c.sw.y)))};
    }
    bool contains(const Extent& e) const {
        return e.left >= left && e.top >= top && e.right <= right && e.bottom <= bottom &&
            e.left < e.right && e.top < e.bottom;
    }
};

// One indexed patch at a time. Even the rotated case reads each KAP
// scanline once per strip, independent of the number of intersecting texels.
struct Patch {
    // Rows are compared a word at a time. Keep one readable after the end.
    static constexpr std::size_t padding = 8;

    const Palette& palette;
    Extent bounds;
    const std::uint8_t* indices;

    int width() const { return bounds.right - bounds.left; }
    int height() const { return bounds.bottom - bounds.top; }
    const std::uint8_t* texel(int u, int v) const {
        return indices + std::ptrdiff_t{v - bounds.top} * width() + (u - bounds.left);
    }
    Pixel at(int u, int v) const { return palette[*texel(u, v)]; }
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
            return static_cast<std::uint8_t>(std::min(v + 0.5 + roundingTolerance, 255.0));
        };
        const auto scale = 1 / mass;
        return {byte(r * scale), byte(g * scale), byte(b * scale), byte(coverage / area)};
    }
};

// Exact areas of a convex footprint over the unit texels of its extent.
// Clipping the outline against every texel is far too slow for the sheared
// cells of an ordinary calibration. Accumulate the signed area right of each
// edge instead, as outline font rasterizers do, and integrate along the row.
class Coverage {
public:
    // Adjacent grid nodes are at most 16 texels apart on either axis.
    static constexpr int maxEdge = 40;

    static bool fits(const Extent& e) { return e.right - e.left <= maxEdge && e.bottom - e.top <= maxEdge; }

    Coverage(const Footprint& cell, const Extent& e)
        : left_(e.left), top_(e.top), columns_(e.right - e.left), rows_(e.bottom - e.top), stride_(columns_ + 2),
          aligned_(cell.nw.y == cell.ne.y && cell.sw.y == cell.se.y &&
                   cell.nw.x == cell.sw.x && cell.ne.x == cell.se.x) {
        if (aligned_) {
            // Unrotated sheets with an affine calibration have separable axes.
            const auto [west, east] = std::minmax(cell.nw.x, cell.ne.x);
            const auto [north, south] = std::minmax(cell.nw.y, cell.sw.y);
            for (int i = 0; i < columns_; ++i) {
                buffer_[i] = std::min(east, left_ + i + 1.0) - std::max(west, double(left_ + i));
            }
            for (int j = 0; j < rows_; ++j) {
                heights_[j] = std::min(south, top_ + j + 1.0) - std::max(north, double(top_ + j));
            }
            return;
        }
        std::fill_n(buffer_.data(), rows_ * stride_, 0.0);
        const auto local = [&](Point p) { return Point{p.x - left_, p.y - top_}; };
        const auto nw = local(cell.nw), ne = local(cell.ne), se = local(cell.se), sw = local(cell.sw);
        edge(nw, ne);
        edge(ne, se);
        edge(se, sw);
        edge(sw, nw);
    }

    // Visit the texels inside the bounds as (x, y, area).
    template<class Add>
    void visit(const Extent& bounds, Add add) const {
        const int first = std::max(bounds.left - left_, 0), last = std::min(bounds.right - left_, columns_);
        const int end = std::min(bounds.bottom - top_, rows_);
        for (int j = std::max(bounds.top - top_, 0); j < end; ++j) {
            if (aligned_) {
                for (int i = first; i < last; ++i) add(left_ + i, top_ + j, heights_[j] * buffer_[i]);
                continue;
            }
            const auto* row = &buffer_[j * stride_];
            double area = 0;
            for (int i = 0; i < first; ++i) area += row[i];
            for (int i = first; i < last; ++i) {
                area += row[i];
                // Texels just outside the outline collect rounding noise.
                if (std::abs(area) > 1e-12) add(left_ + i, top_ + j, std::abs(area));
            }
        }
    }

private:
    void edge(Point a, Point b) {
        if (a.y == b.y) return;
        const double sign = a.y < b.y ? 1 : -1;
        if (sign < 0) std::swap(a, b);
        const auto [low, high] = std::minmax(a.x, b.x);
        const auto slope = (b.x - a.x) / (b.y - a.y);
        auto x = a.x, y = a.y;
        for (int j = static_cast<int>(y); y < b.y; ++j) {
            const auto bottom = std::min(j + 1.0, b.y);
            // Rounding in a nearly level edge must not leave the extent.
            const auto next = bottom == b.y ? b.x : std::clamp(a.x + (bottom - a.y) * slope, low, high);
            segment(&buffer_[j * stride_], std::min(x, next), std::max(x, next), sign * (bottom - y));
            x = next;
            y = bottom;
        }
    }

    // Area to the right of one edge within a row, as differences along x.
    static void segment(double* row, double from, double to, double height) {
        const int i = static_cast<int>(from);
        const int end = ceilInt(to);
        if (end <= i + 1) {
            const auto right = (from + to) * 0.5 - i;
            row[i] += height * (1 - right);
            row[i + 1] += height * right;
            return;
        }
        const auto scale = 1 / (to - from);
        const auto head = 1 - (from - i), tail = to - (end - 1);
        const auto first = 0.5 * scale * head * head, last = 0.5 * scale * tail * tail;
        row[i] += height * first;
        if (end == i + 2) {
            row[i + 1] += height * (1 - first - last);
        } else {
            const auto second = scale * (head + 0.5);
            row[i + 1] += height * (second - first);
            for (int k = i + 2; k < end - 1; ++k) row[k] += height * scale;
            row[end - 1] += height * (1 - second - (end - i - 3) * scale - last);
        }
        row[end] += height * last;
    }

    int left_, top_, columns_, rows_, stride_;
    bool aligned_;
    std::array<double, maxEdge> heights_;
    std::array<double, maxEdge * (maxEdge + 2)> buffer_;
};

// Clip a polygon to each texel. Only the partial cells along the cutline and
// footprints of an implausible size still need this.
template<class Add>
void integrate(const Extent& bounds, const Polygon& shape, Add add) {
    Bounds extent;
    for (unsigned i = 0; i < shape.size; ++i) extent.include(shape.points[i]);
    if (!extent.valid()) return;
    const int x0 = std::max(bounds.left, floorInt(extent.west)), x1 = std::min(bounds.right, ceilInt(extent.east));
    const int y0 = std::max(bounds.top, floorInt(extent.south)), y1 = std::min(bounds.bottom, ceilInt(extent.north));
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

template<class Add>
void integrate(const Extent& bounds, const Footprint& cell, const Extent& e, Add add) {
    if (Coverage::fits(e)) Coverage(cell, e).visit(bounds, add);
    else integrate(bounds, Polygon{{cell.nw, cell.ne, cell.se, cell.sw}, 4}, add);
}

// Area of a footprint per palette index. A cell rarely sees more than a few
// inks, and each needs only one color product and one contrast weight.
class Tally {
public:
    void add(std::uint8_t index, double area) {
        auto& total = areas_[index];
        if (total == 0) used_[count_++] = index;
        total += area;
    }
    std::span<const std::uint8_t> used() const { return {used_.data(), count_}; }
    double area(std::uint8_t index) const { return areas_[index]; }
    void clear() {
        for (const auto index : used()) areas_[index] = 0;
        count_ = 0;
    }

private:
    std::array<double, 256> areas_{};
    std::array<std::uint8_t, 256> used_{};
    std::size_t count_{};
};

// Compare whole words. Most of a chart is one flat ink.
bool flat(const std::uint8_t* texel, int pitch, int columns, int rows) {
    const auto load = [](const std::uint8_t* bytes) {
        std::uint64_t word;
        std::memcpy(&word, bytes, sizeof(word));
        return word;
    };
    const auto ink = 0x0101010101010101ULL * *texel;
    const unsigned unused = columns < 8 ? 64 - 8 * columns : 0;
    for (; rows--; texel += pitch) {
        const auto difference = load(texel) ^ ink;
        if constexpr (std::endian::native == std::endian::little) {
            if (difference << unused) return false;
        } else {
            if (difference >> unused) return false;
        }
        for (int i = 8; i < columns; i += 8) {
            if (load(texel + std::min(i, columns - 8)) != ink) return false;
        }
    }
    return true;
}

// Split a possibly concave PLY ring at the vertices within this row.
// Between consecutive heights crossings are ordered straight edges.
// Only boundary cells need polygon clipping. The others form one span.
struct Edge {
    double top, bottom;
};

struct Cutline {
    std::vector<double> breaks;
    std::vector<Edge> crossings;

    template<class Partial, class Full>
    void visit(std::span<const Point> ring, int y, int west, int east, Partial partial, Full full) {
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
                const auto bound = [=](double x) { return int(std::clamp(x, double(west), double(east))); };
                const auto begin = bound(std::floor(std::min(l.top, l.bottom)));
                const auto end = bound(std::ceil(std::max(r.top, r.bottom)));
                auto inner = end, outer = end;
                if (top == y && bottom == y + 1) {
                    const auto from = bound(std::ceil(std::max(l.top, l.bottom)));
                    const auto to = bound(std::floor(std::min(r.top, r.bottom)));
                    if (from < to) {
                        inner = from;
                        outer = to;
                        full(inner, outer);
                    }
                }
                const auto edge = [&](int x) {
                    const Polygon trap{{Point{l.top, top}, Point{r.top, top},
                                        Point{r.bottom, bottom}, Point{l.bottom, bottom}}, 4};
                    auto part = trap.clip([&](Point p) { return p.x - x; })
                                    .clip([&](Point p) { return x + 1 - p.x; });
                    if (part.size >= 3) partial(x, part);
                };
                for (int x = begin; x < inner; ++x) edge(x);
                for (int x = outer; x < end; ++x) edge(x);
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

using ContrastTable = std::array<std::array<float, 443>, 31>;

const ContrastTable& contrastTable() {
    static const auto table = [] {
        ContrastTable values;
        for (unsigned i = 0; i < values.size(); ++i) {
            for (unsigned j = 0; j < values[i].size(); ++j) {
                values[i][j] = std::pow(std::max(1U, j), i * 0.01);
            }
        }
        return values;
    }();
    return table;
}

struct Contrast {
    const ContrastTable& table;
    double r, g, b;
    unsigned index;
    double fraction;

    double weight(Pixel p) const {
        const auto dr = p[0] - r, dg = p[1] - g, db = p[2] - b;
        const auto d = static_cast<unsigned>(std::sqrt(dr * dr + dg * dg + db * db) + 0.5);
        const double low = table[index][d], high = table[index + 1][d];
        return low + (high - low) * fraction;
    }
};

Contrast guide(const ContrastTable& table, const Pixel* center, int pitch, double exponent) {
    // All terms are whole numbers, so sum them as such.
    std::array<std::uint32_t, 4> sum{};
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const auto p = center[y * pitch + x];
            const std::uint32_t weight = (x == 0 ? 2 : 1) * (y == 0 ? 2 : 1) * p[3];
            for (int c = 0; c < 3; ++c) sum[c] += weight * p[c];
            sum[3] += weight;
        }
    }
    const auto index = std::min(29U, static_cast<unsigned>(100 * exponent));
    const auto scale = 1.0 / sum[3];
    return {table, sum[0] * scale, sum[1] * scale, sum[2] * scale, index, exponent * 100 - index};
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
    const int u = floorInt(center.x), v = floorInt(center.y);
    const auto left = u - (center.x < u + 0.5);
    const auto top = v - (center.y < v + 0.5);
    if (!patch.bounds.contains({left, top, left + 2, top + 2})) return 0;
    original = patch.at(u, v);
    const auto a = patch.at(left, top), b = patch.at(left + 1, top);
    const auto c = patch.at(left, top + 1), d = patch.at(left + 1, top + 1);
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

// The patch at three times its size, with smoothed strokes.
struct Enlarged {
    Extent source, bounds;
    std::vector<Pixel> pixels;
    // Source pixels with the same ink two pixels around them. Nothing
    // below changes such a pixel or the edge of its neighbors.
    std::vector<std::uint8_t> quiet;

    Pixel at(int u, int v) const {
        return pixels[std::size_t(v - bounds.top) * (bounds.right - bounds.left) + (u - bounds.left)];
    }
    bool still(const Extent& e) const {
        if (!source.contains(e)) return false;
        const auto pitch = source.right - source.left;
        auto* row = &quiet[std::size_t(e.top - source.top) * pitch + (e.left - source.left)];
        unsigned all = 1;
        for (int y = e.top; y < e.bottom; ++y, row += pitch) {
            for (int x = 0; x < e.right - e.left; ++x) all &= row[x];
        }
        return all;
    }
};

// Plain loops over bytes. Compilers turn them into vector compares.
void findQuiet(const Patch& patch, std::vector<std::uint8_t>& across, std::vector<std::uint8_t>& quiet) {
    const int width = patch.width(), height = patch.height();
    for (int y = 0; y < height; ++y) {
        const auto* const in = patch.indices + std::size_t(y) * width;
        auto* const out = &across[std::size_t(y) * width];
        for (int x = 2; x < width - 2; ++x) {
            out[x] = (in[x - 2] == in[x]) & (in[x - 1] == in[x]) & (in[x + 1] == in[x]) & (in[x + 2] == in[x]);
        }
    }
    for (int y = 2; y < height - 2; ++y) {
        const auto* const in = patch.indices + std::size_t(y) * width;
        const auto* const run = &across[std::size_t(y) * width];
        auto* const out = &quiet[std::size_t(y) * width];
        const std::ptrdiff_t one = width, two = 2 * one;
        for (int x = 2; x < width - 2; ++x) {
            out[x] = run[x - two] & run[x - one] & run[x] & run[x + one] & run[x + two] &
                (in[x - two] == in[x]) & (in[x - one] == in[x]) & (in[x + one] == in[x]) & (in[x + two] == in[x]);
        }
    }
}

// A 5x5 tent softens the remaining stair steps on the 3x grid. Restore
// contrast around the local midpoint without inventing channel extrema.
// Read the saved rows so the result does not depend on traversal direction.
//
// Ink edges make every test here unpredictable. Evaluate all pixels between
// the first and the last changing one and select by mask, in short loops that
// compilers vectorize for NEON and SSE2 alike.
class StepSoftener {
public:
    explicit StepSoftener(int pitch) : pitch_(pitch), result_(pitch) {
        for (auto& row : saved_) row = Row(pitch);
    }

    static std::size_t bytes(int pitch) { return pitch * (rows * Row::pixelBytes + sizeof(std::uint32_t)); }

    void row(std::vector<Pixel>& pixels, int y, const std::uint8_t* quiet) {
        int first = 0, last = pitch_ / 3;
        while (first < last && quiet[first]) ++first;
        while (last > first && quiet[last - 1]) --last;
        if (first == last) return;
        for (int j = y - 2; j <= y + 2; ++j) save(pixels, j);
        const int begin = std::max(3 * first, 2), end = std::min(3 * last, pitch_ - 2);
        soften(saved_[(y - 2) % rows], saved_[(y - 1) % rows], saved_[y % rows], saved_[(y + 1) % rows],
               saved_[(y + 2) % rows], begin, end);
        auto* const out = &pixels[std::size_t(y) * pitch_];
        const auto* const result = result_.data();
        if (y % 3 != 1) {
            std::memcpy(out + begin, result + begin, std::size_t(end - begin) * sizeof(Pixel));
            return;
        }
        // The center of each source pixel is an anchor.
        for (int x = begin; x < end; ++x) if (x % 3 != 1) std::memcpy(out + x, result + x, sizeof(Pixel));
    }

private:
    static constexpr int rows = 5;

    // One row before it changes, with its horizontal tent and extrema.
    struct Row {
        static constexpr std::size_t pixelBytes = sizeof(std::uint32_t) + 4 * (sizeof(std::uint16_t) + 2);

        Row() = default;
        explicit Row(std::size_t pitch) : pixels(pitch), sum(4 * pitch), low(4 * pitch), high(4 * pitch) {}

        int y{-1};
        std::vector<std::uint32_t> pixels;
        std::vector<std::uint16_t> sum;
        std::vector<std::uint8_t> low, high;
    };

    void save(const std::vector<Pixel>& pixels, int y) {
        auto& row = saved_[y % rows];
        if (row.y == y) return;
        row.y = y;
        const auto* const source = &pixels[std::size_t(y) * pitch_];
        std::memcpy(row.pixels.data(), source, pitch_ * sizeof(Pixel));
        const auto* __restrict in = source->data();
        auto* __restrict sum = row.sum.data();
        auto* __restrict low = row.low.data();
        auto* __restrict high = row.high.data();
        const int end = 4 * (pitch_ - 2);
        for (int i = 8; i < end; ++i) {
            sum[i] = static_cast<std::uint16_t>(in[i - 8] + 2 * in[i - 4] + 3 * in[i] + 2 * in[i + 4] + in[i + 8]);
        }
        for (int i = 8; i < end; ++i) {
            const auto a = std::min(in[i - 8], in[i - 4]), b = std::min(in[i + 4], in[i + 8]);
            low[i] = std::min(std::min(a, b), in[i]);
        }
        for (int i = 8; i < end; ++i) {
            const auto a = std::max(in[i - 8], in[i - 4]), b = std::max(in[i + 4], in[i + 8]);
            high[i] = std::max(std::max(a, b), in[i]);
        }
    }

    // The tent is separable. Combine the five saved rows in blocks that fit
    // in a few vector registers. The last one can overlap the one before.
    void soften(const Row& a, const Row& b, const Row& c, const Row& d, const Row& e, int begin, int end) {
        constexpr int block = 16;
        int x = begin;
        for (; x + block <= end; x += block) softenBlock<block>(a, b, c, d, e, x);
        if (x < end && end - begin >= block) softenBlock<block>(a, b, c, d, e, end - block);
        else for (; x < end; ++x) softenBlock<1>(a, b, c, d, e, x);
    }

    template<int pixels>
    void softenBlock(const Row& a, const Row& b, const Row& c, const Row& d, const Row& e, int x) {
        constexpr int channels = 4 * pixels;
        constexpr auto word = [](Pixel p) { return std::bit_cast<std::uint32_t>(p); };
        constexpr auto inkMask = word({128, 128, 128, 0}), opaque = word({0, 0, 0, 255});
        const auto* __restrict pa = &a.pixels[x];
        const auto* __restrict pb = &b.pixels[x];
        const auto* __restrict pc = &c.pixels[x];
        const auto* __restrict pd = &d.pixels[x];
        const auto* __restrict pe = &e.pixels[x];
        auto* __restrict out = &result_[x];
        // A long straight edge has no stair step. Filtering only its sides
        // would vary stroke weight between anchored centers.
        std::array<std::uint32_t, pixels> steps;
        std::uint32_t any = 0;
        for (int i = 0; i < pixels; ++i) {
            const auto center = pc[i];
            const bool horizontal = (pc[i - 1] == center) & (pc[i + 1] == center);
            const bool vertical = (pb[i] == center) & (pd[i] == center);
            const bool wide = (pc[i - 2] == center) & (pc[i + 2] == center);
            const bool tall = (pa[i] == center) & (pe[i] == center);
            steps[i] = !((horizontal & vertical) | (horizontal & wide) | (vertical & tall));
            any |= steps[i];
        }
        if (!any) {
            std::copy_n(pc, pixels, out);
            return;
        }

        const auto* __restrict sa = &a.sum[4 * x];
        const auto* __restrict sb = &b.sum[4 * x];
        const auto* __restrict sc = &c.sum[4 * x];
        const auto* __restrict sd = &d.sum[4 * x];
        const auto* __restrict se = &e.sum[4 * x];
        const auto extreme = [&](auto member, auto choose, std::uint8_t* __restrict result) {
            const auto* __restrict ra = &(a.*member)[4 * x];
            const auto* __restrict rb = &(b.*member)[4 * x];
            const auto* __restrict rc = &(c.*member)[4 * x];
            const auto* __restrict rd = &(d.*member)[4 * x];
            const auto* __restrict re = &(e.*member)[4 * x];
            for (int i = 0; i < channels; ++i) {
                const auto outer = choose(ra[i], re[i]), inner = choose(rb[i], rd[i]);
                result[i] = choose(choose(outer, inner), rc[i]);
            }
        };
        std::array<std::uint8_t, channels> low, high, value;
        extreme(&Row::low, [](std::uint8_t p, std::uint8_t q) { return std::min(p, q); }, low.data());
        extreme(&Row::high, [](std::uint8_t p, std::uint8_t q) { return std::max(p, q); }, high.data());
        for (int i = 0; i < channels; ++i) {
            // Twice the tent average minus the midpoint, rounded once. The
            // half keeps whole quotients clear of the reciprocal's error.
            const int sum = sa[i] + 2 * sb[i] + 3 * sc[i] + 2 * sd[i] + se[i];
            const int lo = low[i], hi = high[i];
            const auto q = static_cast<int>((static_cast<float>(4 * sum - 81 * (lo + hi) + 81) + 0.5F) * (1.0F / 162));
            value[i] = static_cast<std::uint8_t>(std::min(std::max(q, lo), hi));
        }
        const auto proposal = std::bit_cast<std::array<std::uint32_t, pixels>>(value);
        const auto least = std::bit_cast<std::array<std::uint32_t, pixels>>(low);
        for (int i = 0; i < pixels; ++i) {
            const auto center = pc[i];
            const bool clear = (least[i] & opaque) == opaque;
            const auto softened = (proposal[i] & ~opaque) | (center & opaque);
            const bool sameInk = ((softened & inkMask) == 0) == ((center & inkMask) == 0);
            out[i] = (steps[i] != 0) & clear & sameInk ? softened : center;
        }
    }

    int pitch_;
    std::array<Row, rows> saved_;
    std::vector<std::uint32_t> result_;
};

bool enlarge(const Patch& patch, Enlarged& result, ResourceReservation& work, std::stop_token stop) {
    const int width = patch.width(), height = patch.height(), pitch = 3 * width;
    const auto texels = std::size_t(width) * height, count = 9 * texels;
    if (count > (1U << 20) ||
        !work.tryGrow(count * sizeof(Pixel) + 2 * texels + StepSoftener::bytes(pitch))) {
        throw ResourcePressure("BSB enlargement exceeds available memory");
    }
    result.source = patch.bounds;
    result.bounds = {3 * patch.bounds.left, 3 * patch.bounds.top, 3 * patch.bounds.right, 3 * patch.bounds.bottom};
    result.quiet.resize(texels);
    {
        std::vector<std::uint8_t> across(texels);
        findQuiet(patch, across, result.quiet);
    }
    auto& pixels = result.pixels;
    pixels.resize(count);
    const auto source = [&](int x, int y) { return patch.palette[patch.indices[y * width + x]]; };
    for (int y = 0; y < height; ++y) {
        if (stop.stop_requested()) return false;
        auto* const row = &pixels[std::size_t(3 * y) * pitch];
        for (int x = 0; x < width; ++x) row[3 * x] = row[3 * x + 1] = row[3 * x + 2] = source(x, y);
        std::copy_n(row, pitch, row + pitch);
        std::copy_n(row, pitch, row + 2 * pitch);
    }
    // Four independent sets of non-touching blocks. Phase is absolute
    // in source space so adjacent tiles see the same connectivity tests.
    for (int row = 0; row < 2; ++row) for (int col = 0; col < 2; ++col) {
        for (int y = 2 + ((row + patch.bounds.top) & 1); y + 2 < height; y += 2) {
            if (stop.stop_requested()) return false;
            const auto* const quiet = &result.quiet[std::size_t(y) * width];
            for (int x = 2 + ((col + patch.bounds.left) & 1); x + 2 < width; x += 2) {
                if (!quiet[x]) smoothBlock(source, x, y, &pixels[std::size_t(3 * y) * pitch + 3 * x], pitch);
            }
        }
    }
    if (3 * height < 5 || pitch < 5) return true;
    StepSoftener steps(pitch);
    for (int y = 2; y + 2 < 3 * height; ++y) {
        if (stop.stop_requested()) return false;
        steps.row(pixels, y, &result.quiet[std::size_t(y / 3) * width]);
    }
    return true;
}

// A magnified cell. Blend the smoothed strokes with the area average as the
// scale approaches one, and hold on to the core of the original pixel.
Pixel magnified(const Patch& source, const Enlarged& enlarged, Footprint cell, const Extent& e, double area) {
    if (enlarged.still(e)) {
        const auto ink = source.at(e.left, e.top);
        if (ink[3] == 255) return ink;
    }
    const auto blend = 1 - ramp(0.50, 0.80, std::sqrt(area));
    Pixel original{};
    const auto keep = blend * originalWeight(source, cell.interpolate(0.5, 0.5), original);
    for (auto* p : {&cell.nw, &cell.ne, &cell.se, &cell.sw}) {
        p->x *= 3;
        p->y *= 3;
    }
    const auto fine = Extent::of(cell);
    if (blend == 1 && enlarged.bounds.contains(fine)) {
        // At overzoom most texels fall entirely within a flat fill.
        const auto ink = enlarged.at(fine.left, fine.top);
        bool same = ink[3] == 255 && (keep == 0 || original == ink);
        for (int v = fine.top; same && v < fine.bottom; ++v) {
            for (int u = fine.left; u < fine.right; ++u) same &= enlarged.at(u, v) == ink;
        }
        if (same) return ink;
    }
    Sum sum;
    if (keep > 0) sum.add(original, keep * area);
    integrate(enlarged.bounds, cell, fine, [&](int u, int v, double weight) {
        const auto w = weight * (1 - keep) / 9;
        if (blend < 1) sum.add(source.at(u / 3, v / 3), w * (1 - blend));
        sum.add(enlarged.at(u, v), w * blend);
    });
    return sum.color(area);
}

bool renderStrip(const Patch& source, std::span<const Point> grid, std::span<const Point> cutline,
                 Raster& output, unsigned first, unsigned rows, RasterScaling scaling,
                 ResourceReservation& work, std::stop_token stop) {
    const int width = output.width, stride = width + 3, pitch = width + 2;
    const int begin = first, end = first + rows;
    const auto footprint = [&](int x, int y) {
        const auto* const corner = &grid[std::size_t(y + 1 - begin) * stride + (x + 1)];
        return Footprint{corner[0], corner[1], corner[stride + 1], corner[stride]};
    };
    // Compute the contrast guide only on reduction. Its extra row and
    // column at each edge make it independent of strip and tile boundaries.
    constexpr double magnifiedArea = 0.8 * 0.8, leastReduced = 1.1 * 1.1, mostReduced = 12 * 12;
    bool magnify = false, detail = false;
    for (int y = begin; y < end; ++y) {
        double least = 1e300, most = 0;
        for (int x = 0; x < width; ++x) {
            const auto area = footprint(x, y).area();
            least = std::min(least, area);
            most = std::max(most, area);
        }
        magnify |= least < magnifiedArea;
        detail |= scaling == RasterScaling::detail && most > leastReduced && least < mostReduced;
    }

    struct Ink {
        double area;
        std::uint8_t index;
    };
    // Inks of the cells to be weighted in one row.
    struct Inks {
        std::vector<Ink> values;
        std::vector<std::uint32_t> ends;
    };
    const auto count = detail ? std::size_t(rows + 2) * pitch : 0;
    if (!work.tryGrow(count * sizeof(Pixel) + (detail ? 2 * pitch * sizeof(std::uint32_t) : 0))) {
        throw ResourcePressure("BSB contrast guide exceeds available memory");
    }
    std::vector<Pixel> averages(count);
    std::array<Inks, 2> inks;
    if (detail) for (auto& row : inks) row.ends.resize(pitch);
    // One skewed strip may cross a scale threshold. A neighboring
    // magnified footprint must not change the samples for a reduced one.
    Enlarged enlarged;
    if (magnify && !enlarge(source, enlarged, work, stop)) return false;

    Cutline mask;
    mask.breaks.reserve(cutline.size() + 2);
    mask.crossings.reserve(cutline.size());
    std::vector<Sum> sums(pitch);
    std::vector<int> partial;
    partial.reserve(pitch);
    Tally tally;
    const auto& contrasts = contrastTable();

    // Average every cell in one row by area. This is final except for the
    // cells whose inks are kept to be weighted by contrast.
    const auto average = [&](int y) {
        const bool visible = y >= begin && y < end;
        auto* const averaged = detail ? &averages[std::size_t(y + 1 - begin) * pitch + 1] : nullptr;
        auto* const out = visible ? output.rgba.data() + std::size_t(y) * width * 4 : nullptr;
        if (visible) std::fill_n(out, std::size_t(width) * 4, std::uint8_t{});
        auto& kept = inks[y & 1];
        kept.values.clear();
        int column = -1;
        const auto finish = [&](int x) {
            if (detail) for (; column < x; ++column) kept.ends[column + 1] = kept.values.size();
        };
        const auto write = [&](int x, Pixel color) {
            if (averaged) averaged[x] = color;
            if (visible && x >= 0 && x < width) std::memcpy(out + 4 * x, color.data(), 4);
        };
        const int border = detail ? 1 : 0;
        mask.visit(cutline, y, -border, width + border, [&](int x, Polygon& part) {
            const auto cell = footprint(x, y);
            for (unsigned i = 0; i < part.size; ++i) {
                auto& p = part.points[i];
                p = cell.interpolate(p.x - x, p.y - y);
            }
            auto& sum = sums[x + 1];
            if (std::ranges::find(partial, x) == partial.end()) {
                partial.push_back(x);
                sum = {};
            }
            integrate(source.bounds, part, [&](int u, int v, double area) { sum.add(source.at(u, v), area); });
        }, [&](int from, int to) {
            for (int x = from; x < to; ++x) {
                const auto cell = footprint(x, y);
                const auto area = cell.area();
                const auto e = Extent::of(cell);
                const bool larger = magnify && visible && area < magnifiedArea && x >= 0 && x < width;
                if (larger && !detail) {
                    write(x, magnified(source, enlarged, cell, e, area));
                    continue;
                }
                // Contrast weighting cannot change a flat, fully covered cell.
                // This checks every texel, including narrow isolated marks.
                if (source.bounds.contains(e) &&
                    flat(source.texel(e.left, e.top), source.width(), e.right - e.left, e.bottom - e.top)) {
                    const auto ink = source.at(e.left, e.top);
                    if (ink[3] == 255) {
                        write(x, ink);
                        continue;
                    }
                }
                integrate(source.bounds, cell, e, [&](int u, int v, double part) {
                    tally.add(*source.texel(u, v), part);
                });
                Sum sum;
                for (const auto index : tally.used()) sum.add(source.palette[index], tally.area(index));
                const auto color = sum.color(area);
                write(x, color);
                if (larger) {
                    std::ranges::copy(magnified(source, enlarged, cell, e, area), out + 4 * x);
                } else if (detail && visible && color[3] == 255 && area > leastReduced && area < mostReduced &&
                           x >= 0 && x < width) {
                    finish(x);
                    const auto used = tally.used();
                    auto& values = kept.values;
                    if (values.size() + used.size() > values.capacity()) {
                        const auto capacity = std::max<std::size_t>(1024, 2 * values.capacity());
                        if (!work.tryGrow((capacity - values.capacity()) * sizeof(Ink))) {
                            throw ResourcePressure("BSB contrast weights exceed available memory");
                        }
                        values.reserve(capacity);
                    }
                    for (const auto index : used) values.push_back({tally.area(index), index});
                    finish(x + 1);
                }
                tally.clear();
            }
        });
        for (const auto x : partial) write(x, sums[x + 1].color(footprint(x, y).area()));
        partial.clear();
        finish(width + 1);
    };
    const auto weigh = [&](int y) {
        const auto& kept = inks[y & 1];
        auto* const out = output.rgba.data() + std::size_t(y) * width * 4;
        std::uint32_t next = kept.ends[0];
        for (int x = 0; x < width; ++x) {
            const auto from = std::exchange(next, kept.ends[x + 1]);
            if (from == next) continue;
            const auto area = footprint(x, y).area();
            const auto contrast = guide(contrasts, &averages[std::size_t(y + 1 - begin) * pitch + x + 1], pitch,
                                        strength(std::sqrt(area)));
            Sum sum;
            for (auto i = from; i < next; ++i) {
                const auto p = source.palette[kept.values[i].index];
                sum.add(p, kept.values[i].area, contrast.weight(p));
            }
            std::ranges::copy(sum.color(area), out + 4 * x);
        }
    };
    for (int y = detail ? begin - 1 : begin; y < (detail ? end + 1 : end); ++y) {
        if (stop.stop_requested()) return false;
        average(y);
        // The guide for a row needs the averages of the next one.
        if (detail && y > begin) weigh(y - 1);
    }
    return true;
}

} // namespace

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

bool filterStrip(Scanlines& lines, const Palette& palette, std::vector<Point> grid,
                 std::span<const Point> cutline, Raster& output, unsigned first, unsigned rows,
                 RasterScaling scaling, ResourceReservation work, std::stop_token stop, FilterBatch& batch) {
    Bounds extent;
    for (auto p : grid) extent.include(p);
    const auto limit = [](double value, int end) { return int(std::clamp(value, 0.0, double(end))); };
    // Two pixels for run direction, up to three neighboring block
    // dependencies across the four passes and one for the final stencil.
    constexpr int margin = 6;
    const int x0 = limit(std::floor(extent.west) - margin, lines.columns());
    const int y0 = limit(std::floor(extent.south) - margin, lines.rows());
    const int x1 = limit(std::ceil(extent.east) + margin, lines.columns());
    const int y1 = limit(std::ceil(extent.north) + margin, lines.rows());
    if (x1 <= x0 || y1 <= y0) return true;
    const auto pitch = output.width + 2;
    const auto pixels = std::size_t(x1 - x0) * (y1 - y0);
    const auto bytes = pixels + Patch::padding + lines.columns() + pitch * (sizeof(Sum) + sizeof(int)) +
        (cutline.size() + 2) * (sizeof(Edge) + sizeof(double));
    if (pixels > (4U << 20) || !work.tryGrow(bytes)) {
        throw ResourcePressure("BSB filter patch exceeds available memory");
    }

    std::vector<std::uint8_t> indices(pixels + Patch::padding);
    std::vector<std::uint8_t> scanline(lines.columns());
    lines.limit(y1);
    for (int y = y0; y < y1; ++y) {
        if (stop.stop_requested()) return false;
        const auto pixels = lines.read(y, x0, x1, scanline);
        std::ranges::copy(pixels, indices.data() + (y - y0) * (x1 - x0));
    }

    auto run = [grid = std::move(grid), indices = std::move(indices), work = std::move(work), &palette,
                x0, y0, x1, y1, cutline, &output, first, rows, scaling, stop]() mutable {
        const Patch source{palette, {x0, y0, x1, y1}, indices.data()};
        return renderStrip(source, grid, cutline, output, first, rows, scaling, work, stop);
    };
    if (rows >= 8 && output.width >= 128 && batch.available()) {
        return batch.submit(std::packaged_task<bool()>(std::move(run)));
    }
    return run();
}

} // namespace chart::bsb
