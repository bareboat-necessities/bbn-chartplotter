#include "internal.hpp"
#include "clearance.hpp"
#include "raster.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <queue>

namespace chart_api::chart::routing {
namespace {
struct Cell {
    int x{}, y{};
    bool operator==(const Cell &) const = default;
};

// Charted water on a coarse grid in degrees. The largest scale chart decides
// each cell, whatever the order of the features.
class Sketch {
public:
    static constexpr std::uint8_t uncharted = 255;

    Sketch(GeoPosition a, GeoPosition b, double margin) {
        constexpr double metres = 111'320, maximumCells = 6e6;
        const double middle = (a.latitude + b.latitude) / 2;
        const double east = metres * std::cos(middle * std::numbers::pi / 180);
        const double west = std::min(a.longitude, b.longitude) - margin / east;
        const double south = std::max(-84., std::min(a.latitude, b.latitude) - margin / metres);
        const double wide = std::max(a.longitude, b.longitude) + margin / east - west;
        const double high = std::min(84., std::max(a.latitude, b.latitude) + margin / metres) - south;
        if (west < -180 || west + wide > 179.9 || !(high > 0) || std::abs(middle) > 80)
            return;
        size = std::max(40., std::sqrt(wide * east * high * metres / maximumCells));
        grid = {west, south, size / east, size / metres, 0, 0};
        grid.columns = int(std::ceil(wide / grid.dx)), grid.rows = int(std::ceil(high / grid.dy));
        const size_t cells = grid.count();
        depthRank.assign(cells, uncharted);
        surveyRank.assign(cells, uncharted);
        state.assign(cells, assessed);
    }
    bool empty() const { return !grid.columns; }
    const Raster &raster() const { return grid; }
    double cellMetres() const { return size; }
    GeoBounds bounds() const { return {grid.west, grid.south, grid.west + grid.columns * grid.dx, grid.south + grid.rows * grid.dy}; }
    size_t index(Cell c) const { return size_t(c.y) * grid.columns + c.x; }
    bool contains(Cell c) const { return c.x >= 0 && c.y >= 0 && c.x < grid.columns && c.y < grid.rows; }
    Cell cell(GeoPosition p) const {
        return {int(std::floor((p.longitude - grid.west) / grid.dx)), int(std::floor((p.latitude - grid.south) / grid.dy))};
    }
    GeoPosition centre(Cell c) const { return {grid.south + (c.y + .5) * grid.dy, grid.west + (c.x + .5) * grid.dx}; }
    double east(int y) const {
        return grid.dx * 111'320 * std::cos((grid.south + (y + .5) * grid.dy) * std::numbers::pi / 180);
    }
    int width() const { return grid.columns; }
    size_t count() const { return state.size(); }

    static std::uint8_t rank(const Source &chart) {
        return chart.scale > 0 ? std::uint8_t(std::clamp(std::log2(double(chart.scale)) * 8, 0., 253.)) : 254;
    }
    void depth(const OGRGeometry &area, std::uint8_t scale, bool passable) {
        grid.fill(area, [&](size_t i) {
            if (scale > depthRank[i] || (scale == depthRank[i] && passable))
                return;
            depthRank[i] = scale;
            state[i] = (state[i] & ~water) | (passable ? water : 0);
        });
    }
    void survey(const OGRGeometry &area, std::uint8_t scale, bool usable) {
        grid.fill(area, [&](size_t i) {
            if (scale > surveyRank[i] || (scale == surveyRank[i] && usable))
                return;
            surveyRank[i] = scale;
            state[i] = (state[i] & ~assessed) | (usable ? assessed : 0);
        });
    }
    // A structure of a smaller scale chart yields to the water of a larger one.
    void close(const OGRGeometry &shape, std::optional<std::uint8_t> scale) {
        const auto mark = [&](size_t i) {
            if (!scale || *scale <= depthRank[i])
                state[i] |= closed;
        };
        grid.fill(shape, mark);
        grid.trace(shape, mark);
    }
    bool open(size_t i) const { return (state[i] & (water | assessed | closed)) == (water | assessed); }

private:
    static constexpr std::uint8_t water = 1, assessed = 2, closed = 4;
    Raster grid;
    double size{};
    std::vector<std::uint8_t> depthRank, surveyRank, state;
};

using Shape = std::unique_ptr<OGRGeometry>;
Shape parse(std::span<const std::uint8_t> wkb) {
    OGRGeometry *raw{};
    return OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &raw, wkb.size(), wkbVariantIso) == OGRERR_NONE
               ? Shape(raw) : Shape{};
}

// Without the exact observations of a survey, use only what the chart
// states outright. The proposal is searched and validated afterwards.
bool draw(Sketch &sketch, Queries &q, const RoutingRequest &request, std::stop_token stop) {
    auto vessel = request.vessel;
    if (request.accountForTides && request.conditions) {
        const auto &levels = *request.conditions;
        if (levels.minimumWaterLevelMeters)
            vessel.draftMeters = std::max(.01, *vessel.draftMeters - levels.lowLevel());
        if (levels.maximumLevelAtCrossingsMeters)
            vessel.airDraftMeters = std::max(.01, *vessel.airDraftMeters + levels.highLevel());
    }
    std::vector<Feature> structures, fairways;
    const auto seen = q.visitOutlines(sketch.bounds(), [&](const Feature &f) {
        if (f.modeled)
            return;
        const auto rank = Sketch::rank(f.chart);
        const bool depth = type(f, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"});
        const bool quality = type(f, {"M_QUAL", "QualityOfBathymetricData"});
        if (deckFairway(f))
            fairways.push_back(f);
        const bool blocked = exclusion(f, vessel).has_value();
        if (depth || quality || type(f, {"LNDARE", "LandArea", "UNSARE", "UnsurveyedArea"})) {
            const auto area = parse(f.geometryWkb);
            if (!area)
                return;
            if (quality)
                sketch.survey(*area, rank, !blocked && number(f, "CATZOC").value_or(6) < 5);
            else
                sketch.depth(*area, rank, depth && !blocked);
        } else if (blocked || chartedSpan(f)) {
            structures.push_back(f);
        }
    }, stop, request.dataPolicy);
    if (!seen)
        return false;
    std::vector<const Feature *> lanes;
    for (const auto &f : fairways)
        lanes.push_back(&f);
    for (const auto &f : structures) {
        if (stop.stop_requested())
            return false;
        auto shape = parse(f.geometryWkb);
        if (chartedSpan(f) && !exclusion(f, vessel))
            if (const auto closed = closedDeck(f, lanes))
                shape = closed->empty() ? nullptr : parse(*closed);
        if (shape)
            sketch.close(*shape, generalized(f) ? std::optional{Sketch::rank(f.chart)} : std::nullopt);
    }
    return true;
}

// Any fine path is also a path between these blocks, even through a
// one-cell diagonal gap. A block is open if it has any open cell.
using Endpoints = std::vector<std::pair<size_t, double>>;
struct BlockDistances {
    static constexpr int side = 8;
    static constexpr int unvisited = -1, closed = -2;
    int stride{};
    std::vector<int> distance;

    int block(Cell c) const { return (c.y / side + 1) * stride + c.x / side + 1; }

    bool build(const Sketch &sketch, const Endpoints &starts, const Endpoints &finishes, std::stop_token stop) {
        const auto &grid = sketch.raster();
        const auto at = [&](size_t i) { return block({int(i % grid.columns), int(i / grid.columns)}); };
        stride = (grid.columns + side - 1) / side + 2;
        distance.assign(size_t(stride) * ((grid.rows + side - 1) / side + 2), closed);
        for (int y = 0; y < grid.rows; ++y) {
            if (stop.stop_requested())
                return false;
            if (y && y % 128 == 0)
                std::this_thread::yield();
            auto *row = distance.data() + block({0, y});
            for (int x = 0; x < grid.columns; ++x)
                if (sketch.open(size_t(y) * grid.columns + x))
                    row[x / side] = unvisited;
        }
        std::vector<int> queue;
        const auto visit = [&](int i, int steps) {
            if (distance[i] == unvisited) {
                distance[i] = steps;
                queue.push_back(i);
            }
        };
        for (const auto &end : finishes)
            visit(at(end.first), 0);
        for (size_t i = 0; i < queue.size() && !stop.stop_requested(); ++i) {
            if (i && i % 4096 == 0)
                std::this_thread::yield();
            const int current = queue[i];
            for (int dy : {-stride, 0, stride})
                for (int dx : {-1, 0, 1})
                    visit(current + dy + dx, distance[current] + 1);
        }
        return std::ranges::any_of(starts, [&](const auto &start) { return distance[at(start.first)] >= 0; });
    }

    // Sample a fine path every 'side' steps. Consecutive samples lie in
    // the same or neighbouring blocks. Crossing d blocks thus requires
    // at least (d - 1) * side + 1 fine moves, even starting on an edge.
    int minimumMoves(Cell c) const {
        return distance.empty() ? 0 : std::max(0, (distance[block(c)] - 1) * side + 1);
    }
};

} // namespace

std::optional<std::vector<GeoPosition>> roughCourse(Queries &q, const RoutingRequest &request, double margin,
                                                    std::stop_token stop) {
    const auto a = request.start, b = request.destination;
    Sketch sketch(a, b, margin);
    if (sketch.empty() || !draw(sketch, q, request, stop))
        return {};
    const std::vector<GeoPosition> none;
    const auto &grid = sketch.raster();
    const auto metres = [&](Cell c, GeoPosition p) {
        const auto at = sketch.centre(c);
        return std::hypot((at.longitude - p.longitude) * 111'320 * std::cos(p.latitude * std::numbers::pi / 180),
                          (at.latitude - p.latitude) * 111'320);
    };
    // A berth or a narrow entrance can be too small for the grid. Start and
    // end in the open cells around it, at a price that prefers near ones.
    const auto around = [&](GeoPosition p) {
        Endpoints cells;
        const auto middle = sketch.cell(p);
        for (int reach : {0, 3, 8, 20, 40}) {
            for (int y = -reach; y <= reach; ++y)
                for (int x = -reach; x <= reach; ++x)
                    if (const Cell c{middle.x + x, middle.y + y}; sketch.contains(c) && sketch.open(sketch.index(c)))
                        cells.emplace_back(sketch.index(c), 3 * metres(c, p));
            if (!cells.empty())
                break;
        }
        return cells;
    };
    const auto starts = around(a), finishes = around(b);
    if (starts.empty() || finishes.empty())
        return none;
    BlockDistances blocks;
    if (sketch.count() >= 131072 && !blocks.build(sketch, starts, finishes, stop))
        return stop.stop_requested() ? std::nullopt : std::optional{none};
    std::map<size_t, double> finish(finishes.begin(), finishes.end());
    const auto room = clearanceGrid(grid.columns, grid.rows, 4, [&](size_t i) { return sketch.open(i); }, stop);
    if (room.empty())
        return {};

    constexpr float unknown = std::numeric_limits<float>::infinity();
    constexpr std::array<Cell, 8> steps{{{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}}};
    std::vector<float> cost(sketch.count(), unknown);
    std::vector<std::uint8_t> from(sketch.count(), 8);
    using Item = std::pair<float, std::uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
    const auto cell = [&](size_t i) { return Cell{int(i % sketch.width()), int(i / sketch.width())}; };
    // Octile distance on a rectangular grid. Price the shared displacement
    // as diagonal steps and the rest as straight steps. Use the narrowest
    // longitude spacing on the grid so higher latitudes cannot make a step
    // cheaper. All bank penalties are >= 1. The final off-grid connection
    // costs three times straight distance, covering even a fractional step.
    const double north = sketch.cellMetres();
    std::vector<double> east(grid.rows), diagonal(grid.rows);
    for (int y = 0; y < grid.rows; ++y) {
        east[y] = sketch.east(y);
        diagonal[y] = std::hypot(east[y], north);
    }
    const double narrow = std::min(east.front(), east.back());
    const double corner = std::hypot(narrow, north);
    const double goalX = (b.longitude - grid.west) / grid.dx - .5;
    const double goalY = (b.latitude - grid.south) / grid.dy - .5;
    const auto ahead = [&](Cell c) {
        if (request.algorithm == RoutingAlgorithm::dijkstra)
            return 0.;
        const double x = std::abs(c.x - goalX), y = std::abs(c.y - goalY);
        const double shared = std::min(x, y);
        const double octile = shared * corner + (x - shared) * narrow + (y - shared) * north;
        return std::max(octile, blocks.minimumMoves(c) * std::min(narrow, north));
    };
    for (auto [i, price] : starts) {
        cost[i] = float(price);
        queue.emplace(float(cost[i] + ahead(cell(i))), std::uint32_t(i));
    }
    double best = std::numeric_limits<double>::infinity();
    size_t last = sketch.count();
    for (size_t n = 0; !queue.empty() && queue.top().first < best; ++n) {
        if (n % 2048 == 0) {
            if (stop.stop_requested())
                return {};
            if (n)
                std::this_thread::yield();
        }
        const auto [bound, i] = queue.top();
        queue.pop();
        const auto here = cell(i);
        if (bound > float(cost[i] + ahead(here)))
            continue;
        if (const auto end = finish.find(i); end != finish.end() && cost[i] + end->second < best) {
            best = cost[i] + end->second;
            last = i;
        }
        for (std::uint8_t s = 0; s < steps.size(); ++s) {
            const Cell next{here.x + steps[s].x, here.y + steps[s].y};
            if (!sketch.contains(next))
                continue;
            const auto j = sketch.index(next);
            if (!room[j] || cost[j] <= cost[i])
                continue;
            // Keep to the middle of a channel, where the detailed search has room.
            constexpr std::array crowded{0., 2.5, 1.7, 1.3, 1.};
            const double length = !steps[s].x ? north : !steps[s].y ? east[here.y] : diagonal[here.y];
            const auto price = float(cost[i] + length * crowded[room[j]]);
            if (price < cost[j]) {
                cost[j] = price;
                from[j] = s;
                queue.emplace(float(price + ahead(next)), std::uint32_t(j));
            }
        }
    }
    if (last == sketch.count())
        return none;
    OGRLineString track;
    track.addPoint(b.longitude, b.latitude);
    for (auto i = last;;) {
        const auto here = cell(i);
        const auto at = sketch.centre(here);
        track.addPoint(at.longitude, at.latitude);
        if (from[i] == 8)
            break;
        i = sketch.index({here.x - steps[from[i]].x, here.y - steps[from[i]].y});
    }
    track.addPoint(a.longitude, a.latitude);
    // One degree of longitude is shorter, so this keeps within two cells.
    const Shape simple(track.Simplify(2 * sketch.cellMetres() / 111'320));
    std::vector<GeoPosition> course;
    if (simple)
        for (const auto &p : *simple->toLineString())
            course.push_back({p.getY(), p.getX()});
    std::ranges::reverse(course);
    // Remove the long stair steps of an eight-way course in open water.
    // Keep bends near a bank. This only guides the detailed window search.
    std::vector<GeoPosition> direct;
    for (size_t i = 0; i < course.size();) {
        if (stop.stop_requested())
            return {};
        direct.push_back(course[i]);
        size_t next = std::min(i + 32, course.size() - 1);
        for (; next > i + 1; --next) {
            OGRLineString chord;
            chord.addPoint(course[i].longitude, course[i].latitude);
            chord.addPoint(course[next].longitude, course[next].latitude);
            bool clear = true;
            grid.trace(chord, [&](size_t j) { clear &= room[j] == 4; });
            if (clear)
                break;
        }
        i = std::max(next, i + 1);
    }
    return direct;
}
} // namespace chart_api::chart::routing
