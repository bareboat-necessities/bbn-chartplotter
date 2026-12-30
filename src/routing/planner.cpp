#include "planner.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <optional>
#include <queue>
#include <thread>

namespace chart_api::chart::routing {
namespace {
using Cell = WaterMap::Cell;
using Path = Planner::Path;
constexpr double degree = 111'320, unknown = std::numeric_limits<double>::infinity();

double metres(GeoPosition a, GeoPosition b) {
    const double east = std::cos((a.latitude + b.latitude) * std::numbers::pi / 360);
    return std::hypot((b.longitude - a.longitude) * east, b.latitude - a.latitude) * degree;
}
double length(std::span<const GeoPosition> path) {
    double sum = 0;
    for (size_t i = 1; i < path.size(); ++i)
        sum += metres(path[i - 1], path[i]);
    return sum;
}
GeoPosition between(GeoPosition a, GeoPosition b, double share) {
    return {std::lerp(a.latitude, b.latitude, share), std::lerp(a.longitude, b.longitude, share)};
}
GeoBounds around(std::span<const GeoPosition> points, double margin) {
    GeoBounds box{180, 90, -180, -90};
    for (auto p : points) {
        box.west = std::min(box.west, p.longitude), box.east = std::max(box.east, p.longitude);
        box.south = std::min(box.south, p.latitude), box.north = std::max(box.north, p.latitude);
    }
    const double east = degree * std::max(.1, std::cos((box.south + box.north) * std::numbers::pi / 360));
    return {box.west - margin / east, box.south - margin / degree, box.east + margin / east, box.north + margin / degree};
}
// Follow the way across the date line.
Path unrolled(Path path) {
    for (size_t i = 1; i < path.size(); ++i)
        path[i].longitude += 360 * std::round((path[i - 1].longitude - path[i].longitude) / 360);
    return path;
}

// The way to each cell of a map, weighted by a price per metre. The front moves
// at the same speed in every direction, so the grid does not favour its axes.
class Front {
public:
    struct Seed {
        Cell cell;
        double cost{};
    };
    using Price = std::function<double(const WaterMap::Look &)>;

    // Stay within the cells of an optional region.
    Front(WaterMap &map, Price price, std::function<bool(Cell)> region = {})
        : map(map), price(std::move(price)), region(std::move(region)), side(map.blockSide()), blocks(map.blockCount()) {}

    // At least this many metres from a cell to a target.
    std::function<double(Cell)> towards(GeoPosition target) const {
        const auto end = map.cell(target);
        const double hy = map.cellMetres(), width = map.east(std::clamp(end.y, 0, map.rows() - 1));
        return [this, end, hy, width](Cell c) {
            const double x = (c.x - end.x) * std::min(width, map.east(c.y)), y = (c.y - end.y) * hy;
            return std::sqrt(x * x + y * y);
        };
    }

    // Spread from the seeds. `ahead` never overestimates the rest of the way to
    // the target. `reached` gets each cell when its way is final, and ends the
    // search with false. False if that did not happen.
    bool run(std::span<const Seed> seeds, const std::function<double(Cell)> &ahead, size_t limit, std::stop_token stop,
             const std::function<bool(Cell, double cost, double least)> &reached) {
        struct Item {
            float least;
            Cell cell;
            bool operator>(const Item &other) const { return least > other.least; }
        };
        std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
        const double hy = map.cellMetres();
        const auto push = [&](Cell c, Node &node, double cost) {
            node.cost = float(cost);
            queue.push({float(cost + (ahead ? ahead(c) : 0.)), c});
        };
        for (const auto &seed : seeds)
            if (map.contains(seed.cell))
                if (auto &node = at(seed.cell); seed.cost < node.cost)
                    push(seed.cell, node, seed.cost);
        while (!queue.empty()) {
            const auto [least, c] = queue.top();
            queue.pop();
            auto &here = at(c);
            if (here.done)
                continue;
            here.done = true;
            if (!reached(c, here.cost, least))
                return true;
            if (++count >= limit)
                return false;
            if (count % 4096 == 0) {
                if (stop.stop_requested() || !map.usable())
                    return false;
                std::this_thread::yield();
            }
            // Most cells and their neighbours lie in one block.
            const int u = c.x & (side - 1), v = c.y & (side - 1);
            const bool inside = u > 1 && v > 1 && u < side - 2 && v < side - 2;
            const auto cost = [&](int x, int y) -> double {
                if (!inside)
                    return settled({c.x + x, c.y + y});
                const auto &node = (&here)[y * side + x];
                return node.done ? node.cost : unknown;
            };
            const double hx = map.east(c.y);
            bool open[4]{};
            constexpr Cell axes[]{{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
            for (int i = 0; i < 4; ++i) {
                const auto [x, y] = axes[i];
                const Cell n{c.x + x, c.y + y};
                if (!inside && !map.contains(n))
                    continue;
                auto &node = inside ? (&here)[y * side + x] : at(n);
                const double weight = value(node, n);
                if (!(weight > 0))
                    continue;
                open[i] = true;
                if (node.done)
                    continue;
                const double a = std::min(cost(x - 1, y), cost(x + 1, y));
                const double b = std::min(cost(x, y - 1), cost(x, y + 1));
                double best = std::min(a + hx * weight, b + hy * weight);
                if (a < unknown && b < unknown) {
                    // Both neighbours lie on one plane wave.
                    const double p = 1 / (hx * hx), q = 1 / (hy * hy), sum = p * a + q * b;
                    const double root = sum * sum - (p + q) * (p * a * a + q * b * b - weight * weight);
                    if (root >= 0)
                        if (const double t = (sum + std::sqrt(root)) / (p + q); t >= std::max(a, b))
                            best = std::min(best, t);
                }
                if (float(best) < node.cost)
                    push(n, node, best);
            }
            const double diagonal = std::sqrt(hx * hx + hy * hy);
            for (int i = 0; i < 4; ++i) {
                if (!open[i] || !open[(i + 1) % 4])
                    continue;
                const int x = axes[i].x + axes[(i + 1) % 4].x, y = axes[i].y + axes[(i + 1) % 4].y;
                const Cell n{c.x + x, c.y + y};
                if (!inside && !map.contains(n))
                    continue;
                auto &node = inside ? (&here)[y * side + x] : at(n);
                if (node.done)
                    continue;
                const double weight = value(node, n);
                if (const double best = here.cost + diagonal * weight; weight > 0 && float(best) < node.cost)
                    push(n, node, best);
            }
        }
        exhausted = true;
        return false;
    }

    // No way leads further.
    bool sealed() const { return exhausted; }
    size_t expanded() const { return count; }
    double settled(Cell c) {
        if (!map.contains(c) || !blocks[map.blockOf(c)])
            return unknown;
        const auto &node = at(c);
        return node.done ? node.cost : unknown;
    }
    // From the seed that leads to a settled cell.
    std::vector<Cell> way(Cell c) {
        std::vector<Cell> cells{c};
        for (auto cost = settled(c); cost < unknown;) {
            Cell best = c;
            double steepest = 0;
            const double hx = map.east(c.y), hy = map.cellMetres();
            for (int y = -1; y <= 1; ++y)
                for (int x = -1; x <= 1; ++x) {
                    const Cell n{c.x + x, c.y + y};
                    if (!(x || y) || (x && y && !(open({n.x, c.y}) && open({c.x, n.y}))))
                        continue;
                    if (const double slope = (cost - settled(n)) / std::hypot(x * hx, y * hy); slope > steepest)
                        steepest = slope, best = n;
                }
            if (!steepest)
                break;
            c = best;
            cost = settled(c);
            cells.push_back(c);
        }
        std::ranges::reverse(cells);
        return cells;
    }

private:
    struct Node {
        float cost{std::numeric_limits<float>::infinity()};
        // Not known yet if negative.
        float weight{-1};
        bool done{};
    };
    Node &at(Cell c) {
        auto &block = blocks[map.blockOf(c)];
        if (!block)
            block = std::make_unique<Node[]>(size_t(side) * side);
        return block[map.within(c)];
    }
    double value(Node &node, Cell c) {
        if (node.weight < 0)
            node.weight = region && !region(c) ? 0.f : float(price(map.look(c)));
        return node.weight;
    }
    bool open(Cell c) { return map.contains(c) && value(at(c), c) > 0; }

    WaterMap &map;
    Price price;
    std::function<bool(Cell)> region;
    int side;
    std::vector<std::unique_ptr<Node[]>> blocks;
    size_t count{};
    bool exhausted{};
};

struct ByPlace {
    bool operator()(Cell a, Cell b) const { return std::pair{a.y, a.x} < std::pair{b.y, b.x}; }
};
} // namespace

// Coarse cells that can be reached from a point over the fine map.
struct Planner::Exits {
    struct Door {
        Cell fine;
        double cost{};
    };
    std::unique_ptr<Front> front;
    std::map<Cell, Door, ByPlace> doors;
    // The other end lies in the same narrow waters.
    std::optional<Cell> other;
    bool sealed{};

    Path way(Cell door, GeoPosition from, const WaterMap &map) const {
        Path path{from};
        if (front)
            for (auto c : front->way(doors.at(door).fine))
                path.push_back(map.centre(c));
        return path;
    }
};

// The surroundings of a way in cells of the wide map. Everything if empty.
struct Planner::Lane {
    std::set<Cell, ByPlace> cells;
    // The wide map is too rough for the narrow waters around the ends.
    std::array<Cell, 2> ends;
    // Cells that lead nowhere.
    std::set<Cell, ByPlace> shut;

    bool contains(Cell c) const {
        constexpr int free = 30;
        const auto close = [c](Cell end) { return std::max(std::abs(c.x - end.x), std::abs(c.y - end.y)) <= free; };
        return cells.empty() || close(ends[0]) || close(ends[1]) || cells.contains(c);
    }
    void add(Cell middle) {
        constexpr int beside = 6;
        for (int y = -beside; y <= beside; ++y)
            for (int x = -beside; x <= beside; ++x)
                cells.insert({middle.x + x, middle.y + y});
    }
};

// Several cells to each side of the vessel, but no more than half of those to
// which a map knows the distance to a danger.
static double fineCell(double narrow, double coarse) {
    return std::clamp(narrow / 4, 3., std::max(coarse / 2, narrow / 8));
}

Planner::Planner(Queries &q, const RoutingRequest &request, Path way, std::stop_token stopping, bool sketch)
    : stop(stopping), points(unrolled(way)), given(std::move(way)), narrow(straightRadius(request.vessel)),
      size(std::clamp(length(points) / 1500, 25., 75.)), budget(16 * request.edgeBudget),
      dijkstra(request.algorithm == RoutingAlgorithm::dijkstra), region(around(points, .5 * length(points) + 30'000)),
      shapes(q, request, points, region, 256 * size, sketch, stopping), wide(shapes, region, 4 * size, {64, 2, true}),
      coarse(shapes, region, size, {256, 16, true}), fine(shapes, region, fineCell(narrow, size), {128, 16, false}),
      turningRadius(request.vessel.minimumTurningRadiusMeters), comfort((fine.reach() - 1) * fine.cellMetres()),
      corner(2 * fine.cellMetres()) {
    using enum RoutingMode;
    if (request.mode == fastestPassage && request.accountForCurrents && request.conditions && request.vessel.cruisingSpeedKnots) {
        const double speed = *request.vessel.cruisingSpeedKnots * 1852 / 3600;
        stream = {request.conditions->eastCurrentMetersPerSecond.value_or(0) / speed,
                  request.conditions->northCurrentMetersPerSecond.value_or(0) / speed};
    }
    // The shortest way passes as close to a danger as the vessel may. Otherwise
    // keep some distance, and accept a little more of it for a straighter way.
    if (request.mode == shortestDistance || request.mode == fastestPassage)
        return;
    near = .6, regulated = .2;
    corner = std::max(request.turnPenaltyMeters, std::clamp(length(points) * .001, 40., 150.));
    if (request.mode == fewestTurns)
        corner *= 4;
    clearance = request.mode == greatestClearance;
    outside = request.mode == preferredChannels ? 1 : 0;
}

GeoPosition Planner::local(GeoPosition p) const {
    p.longitude += 360 * std::round(((region.west + region.east) / 2 - p.longitude) / 360);
    return p;
}
GeoPosition Planner::world(GeoPosition p) const {
    if (const auto known = std::ranges::find(points, p); known != points.end())
        return given[size_t(known - points.begin())];
    if (std::abs(p.longitude) > 180)
        p.longitude -= std::copysign(360, p.longitude);
    return p;
}

double Planner::danger(double metres) const {
    return clearance ? 1 / (1 + std::max(0., metres - narrow) / 10)
                     : near * std::clamp((comfort - metres) / (comfort - narrow), 0., 1.);
}
double Planner::current(GeoPosition a, GeoPosition b) const {
    const auto [east, north] = stream;
    if (!east && !north)
        return 1;
    const double x = (b.longitude - a.longitude) * std::cos((a.latitude + b.latitude) * std::numbers::pi / 360),
                 y = b.latitude - a.latitude, whole = std::hypot(x, y);
    if (!(whole > 0))
        return 1;
    const double across = (east * y - north * x) / whole;
    const double made = std::abs(across) < 1 ? std::sqrt(1 - across * across) + (east * x + north * y) / whole : 0;
    return made > 0 ? (1 + std::hypot(east, north)) / made : unknown;
}

// The boundary lies about half a cell beyond the last one that it does not touch.
double Planner::finePrice(const WaterMap::Look &l) const {
    const double free = (l.room - .7) * fine.cellMetres();
    return l.open && free >= narrow ? 1 + danger(free) + extra(l) : 0;
}
double Planner::coarsePrice(const WaterMap::Look &l, bool hopeful) const {
    if (!l.open)
        return hopeful && l.mixed ? 4 : 0;
    return (l.room < 1 ? 1.8 : l.room < 2 ? 1.3 : 1.) + (clearance ? danger(l.room * size) : 0.) + extra(l);
}
bool Planner::required(GeoPosition p) const {
    return std::ranges::any_of(points, [&](auto end) { return metres(p, end) < 1.5 * narrow + 2 * fine.cellMetres(); });
}

// Price of a short straight line, infinite if something is in the way.
double Planner::piece(GeoPosition a, GeoPosition b, double limit) {
    const double whole = metres(a, b), size = fine.cellMetres();
    double sum = 0;
    for (double at = 0;;) {
        const auto p = between(a, b, whole > 0 ? at / whole : 0);
        const auto wide = coarse.look(coarse.cell(p));
        const double certain = wide.open ? (wide.room - 1.42) * coarse.cellMetres() : 0;
        double price, step;
        if (certain > comfort) {
            price = 1 + extra(wide) + (clearance ? danger(certain) : 0.);
            step = std::max(size, clearance ? certain / 4 : certain - comfort);
            // The next channel can begin anywhere.
            if (outside)
                step = std::min(step, coarse.cellMetres() / 2);
        } else {
            const auto look = fine.look(fine.cell(p));
            price = finePrice(look);
            if (!(price > 0)) {
                if (!look.open || !required(p))
                    return unknown;
                price = 1 + near;
            }
            step = clearance || outside ? size : std::max(size, (look.room - 1.5) * size - comfort);
        }
        if (at + step >= whole)
            return sum + (whole - at) * price;
        if (sum + whole - at > limit)
            return unknown;
        sum += step * price;
        at += step;
    }
}
// The same for a leg of any length. A long one is not straight on the maps.
double Planner::cost(GeoPosition a, GeoPosition b, double limit) {
    ++priced;
    const double slower = current(a, b);
    if (!(slower < unknown))
        return unknown;
    limit /= slower;
    // Meridians converge faster at high latitudes.
    const double straight = 8000 / std::sqrt(std::max(1., std::abs(std::tan(a.latitude * std::numbers::pi / 180))));
    const double whole = metres(a, b);
    if (whole <= straight)
        return slower * piece(a, b, limit);
    const GeoPoint from{a.longitude, a.latitude};
    const auto line = ::chart::geodesicInverse(from, {b.longitude, b.latitude});
    const int parts = int(std::ceil(whole / straight));
    const auto along = [&](int part) {
        const auto p = ::chart::geodesicDirect(from, line.initialBearingDegrees, line.distanceMetres * part / parts);
        return local({p.latitude, p.longitude});
    };
    // Start with the last part. A closed end is common, and the maps along the
    // whole leg need not be drawn for it.
    const auto last = along(parts - 1);
    double rest = whole * (parts - 1) / parts;
    double sum = piece(last, b, limit - rest);
    for (int i = 1; i < parts; ++i) {
        if (!(sum < unknown && sum + rest <= limit))
            return unknown;
        const auto end = i + 1 < parts ? along(i) : last;
        rest = whole * (parts - 1 - i) / parts;
        sum += piece(a, end, limit - sum - rest);
        a = end;
    }
    return sum <= limit ? slower * sum : unknown;
}
// A navigator prefers few waypoints to the last metre of distance.
double Planner::turn(GeoPosition a, GeoPosition b, GeoPosition c) const {
    if (!turningRadius)
        return corner;
    const double east = std::cos(b.latitude * std::numbers::pi / 180);
    const double x = (b.longitude - a.longitude) * east, y = b.latitude - a.latitude;
    const double u = (c.longitude - b.longitude) * east, v = c.latitude - b.latitude;
    const double angle = std::atan2(std::abs(x * v - y * u), x * u + y * v);
    const double tangent = turningRadius * std::tan(angle / 2);
    return corner + (tangent > .45 * std::min(metres(a, b), metres(b, c)) ? 1e6 : 0.);
}

bool Planner::underLowerSpan() const {
    for (size_t i = 1; i < points.size(); ++i)
        if (shapes.underLowerSpan(points[i - 1], points[i]))
            return true;
    return false;
}

bool Planner::direct() {
    if (!usable())
        return true;
    for (size_t i = 1; i < points.size(); ++i)
        if (!(cost(points[i - 1], points[i]) < unknown) && !shapes.underLowerSpan(points[i - 1], points[i]))
            return false;
    return true;
}

// The nearest cell of the fine map with enough room.
std::optional<Planner::Cell> Planner::opening(GeoPosition p) {
    const auto middle = fine.cell(p);
    const int reach = int(std::ceil(2 * narrow / fine.cellMetres()));
    std::optional<Cell> best;
    double closest = unknown;
    for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x) {
            const Cell c{middle.x + x, middle.y + y};
            if (const double apart = std::hypot(x, y); apart < closest && finePrice(fine.look(c)) > 0 &&
                                                       piece(p, fine.centre(c)) < unknown)
                closest = apart, best = c;
        }
    return best;
}

Planner::Exits Planner::exits(GeoPosition p, std::optional<GeoPosition> other) {
    Exits result;
    const auto own = coarse.cell(p);
    if (const auto look = coarse.look(own); look.open && (look.room - 1.42) * size > comfort) {
        result.doors[own] = {};
        return result;
    }
    const auto from = opening(p);
    if (!from) {
        result.sealed = true;
        return result;
    }
    result.front = std::make_unique<Front>(fine, [this](const auto &look) { return finePrice(look); });
    const auto end = other && metres(p, *other) < 20'000 ? opening(*other) : std::nullopt;
    const double extra = 4 * size;
    double first = unknown;
    const Front::Seed seed{*from, 0};
    result.front->run({&seed, 1}, {}, within(1'000'000), stop, [&](Cell c, double cost, double) {
        if (end && c == *end)
            result.other = c;
        const auto door = coarse.cell(fine.centre(c));
        if (coarse.look(door).open && !result.doors.contains(door)) {
            result.doors[door] = {c, cost};
            first = std::min(first, cost);
        }
        return !result.other && cost <= first + extra;
    });
    result.sealed = result.doors.empty() && !result.other && result.front->sealed();
    expanded += result.front->expanded();
    return result;
}

// The way around islands and shoals on the wide map, and its cost.
double Planner::lane(GeoPosition a, GeoPosition b, bool hopeful, Lane &result) {
    Front front(wide, [&](const auto &l) { return l.open || (hopeful && l.mixed) ? 1. + extra(l) : 0.; },
                [&](Cell c) { return !result.shut.contains(c); });
    // Both ends can lie in narrow waters. The coarse map leads out of them.
    const int near = hopeful ? 1 : 3;
    std::vector<Front::Seed> seeds;
    const auto start = wide.cell(a), end = wide.cell(b);
    for (int y = -near; y <= near; ++y)
        for (int x = -near; x <= near; ++x)
            if (const Cell c{start.x + x, start.y + y}; hopeful || wide.look(c).open)
                seeds.push_back({c, metres(a, wide.centre(c))});
    double best = unknown;
    Cell last;
    front.run(seeds, dijkstra ? nullptr : front.towards(b), within(4'000'000), stop, [&](Cell c, double cost, double least) {
        if (std::abs(c.x - end.x) <= near && std::abs(c.y - end.y) <= near)
            if (const double whole = cost + metres(wide.centre(c), b); whole < best)
                best = whole, last = c;
        return least < best;
    });
    expanded += front.expanded();
    result.cells.clear();
    result.ends = {start, end};
    if (best < unknown)
        for (auto c : front.way(last))
            result.add(c);
    return best;
}

// The cells of a map around those that a front over smaller cells has reached.
// They are at most partly open and lead nowhere from this side.
static std::set<Cell, ByPlace> wall(Front &front, WaterMap &small, GeoPosition from, WaterMap &large,
                                    const std::function<bool(Cell)> &region) {
    const int half = int(large.cellMetres() / small.cellMetres() / 2);
    const auto reached = [&](Cell c) {
        const auto middle = small.cell(large.centre(c));
        for (int y = -half; y <= half; ++y)
            for (int x = -half; x <= half; ++x)
                if (front.settled({middle.x + x, middle.y + y}) < unknown)
                    return true;
        return false;
    };
    std::set<Cell, ByPlace> inside, found;
    std::vector<Cell> queue{large.cell(from)};
    inside.insert(queue.front());
    for (size_t n = 0; front.sealed() && n < queue.size(); ++n)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const Cell c{queue[n].x + x, queue[n].y + y};
                if (inside.contains(c) || found.contains(c) || !region(c))
                    continue;
                if (reached(c)) {
                    inside.insert(c);
                    queue.push_back(c);
                } else if (const auto look = large.look(c); look.mixed || (look.open && look.room < 1)) {
                    found.insert(c);
                }
            }
    return found;
}

// A way over the coarse map, and over the fine one at both ends. Its cost is
// infinite if there is none.
double Planner::rough(GeoPosition a, GeoPosition b, Lane &lane, bool hopeful, Path &path) {
    const auto from = exits(a, b);
    if (from.other) {
        path = {a};
        for (auto c : from.front->way(*from.other))
            path.push_back(fine.centre(c));
        path.push_back(b);
        return from.front->settled(*from.other);
    }
    const auto to = exits(b, a);
    std::vector<Front::Seed> seeds;
    for (const auto &[cell, door] : from.doors)
        seeds.push_back({cell, door.cost});
    Front front(coarse, [&](const auto &look) { return coarsePrice(look, hopeful); },
                [&](Cell c) { return lane.contains(wide.cell(coarse.centre(c))); });
    double best = unknown;
    Cell last;
    // A long search over open water rarely finds a gap. The hopeful one does.
    const size_t most = hopeful || !lane.cells.empty() ? 8'000'000 : thorough ? 2'000'000 : 400'000;
    front.run(seeds, dijkstra ? nullptr : front.towards(b), within(most), stop, [&](Cell c, double cost, double least) {
        if (const auto door = to.doors.find(c); door != to.doors.end() && cost + door->second.cost < best)
            best = cost + door->second.cost, last = c;
        return least < best;
    });
    expanded += front.expanded();
    if (!(best < unknown)) {
        if (!lane.cells.empty())
            lane.shut.merge(wall(front, coarse, a, wide, [&](Cell c) { return lane.contains(c); }));
        return best;
    }
    const auto middle = front.way(last);
    path = from.way(middle.front(), a, fine);
    for (auto c : middle)
        path.push_back(coarse.centre(c));
    auto rest = to.way(last, b, fine);
    path.insert(path.end(), rest.rbegin(), rest.rend());
    return best;
}

// Whether one of the narrow passages that the wide map cannot show leads to a
// shorter way.
bool Planner::shorter(GeoPosition a, GeoPosition b, Lane &result, double limit) {
    Lane around;
    for (int tries = 0; tries < 4 && usable() && !stop.stop_requested(); ++tries) {
        const auto before = around.shut.size();
        if (!(lane(a, b, true, around) < limit))
            return false;
        Path path;
        if (const double cost = rough(a, b, around, false, path); cost < unknown) {
            if (cost < limit)
                result = std::move(around);
            return cost < limit;
        }
        if (around.shut.size() == before)
            return false;
    }
    return false;
}

// Replace the parts that the fine map shows as blocked. Close the coarse map
// where there is no way.
bool Planner::refine(Path &path) {
    Path result{path.front()};
    const auto passes = [&](size_t i) { return piece(path[i], path[i]) < unknown; };
    for (size_t i = 0; i + 1 < path.size();) {
        if (stop.stop_requested())
            return false;
        if (piece(path[i], path[i + 1]) < unknown) {
            result.push_back(path[++i]);
            continue;
        }
        // From some way before the first to some way after the last obstacle
        // of a group.
        constexpr double group = 6;
        const double near = group * coarse.cellMetres();
        size_t j = i + 1;
        for (double clear = 0; j + 1 < path.size(); ++j) {
            clear = passes(j) && piece(path[j], path[j + 1]) < unknown ? clear + metres(path[j], path[j + 1]) : 0;
            if (clear >= near)
                break;
        }
        for (double back = 0; result.size() > 1 && back < near;) {
            back += metres(result.back(), result[result.size() - 2]);
            result.pop_back();
        }
        const auto from = opening(result.back()), to = opening(path[j]);
        if (from && to) {
            Path ends(path.begin() + i, path.begin() + j + 1);
            ends.push_back(result.back());
            const auto box = around(ends, 1000 + 10 * coarse.cellMetres());
            const auto within = [&box](GeoPosition p) {
                return p.longitude >= box.west && p.longitude <= box.east && p.latitude >= box.south && p.latitude <= box.north;
            };
            Front front(fine, [this](const auto &look) { return finePrice(look); },
                        [&](Cell c) { return within(fine.centre(c)); });
            const Front::Seed seed{*from, 0};
            const bool found = front.run({&seed, 1}, dijkstra ? nullptr : front.towards(fine.centre(*to)), this->within(400'000), stop,
                                         [&](Cell c, double, double) { return !(c == *to); });
            expanded += front.expanded();
            if (found) {
                for (auto c : front.way(*to))
                    result.push_back(fine.centre(c));
                result.push_back(path[j]);
                i = j;
                continue;
            }
            const auto inner = around(ends, 1000 + 8 * coarse.cellMetres());
            const auto closed = wall(front, fine, fine.centre(*from), coarse, [&](Cell c) {
                const auto p = coarse.centre(c);
                return p.longitude >= inner.west && p.longitude <= inner.east && p.latitude >= inner.south &&
                       p.latitude <= inner.north;
            });
            for (auto c : closed)
                coarse.bar(c);
            if (!closed.empty())
                return false;
        }
        for (size_t k = i; k <= j; ++k)
            if (const auto c = coarse.cell(path[k]); !passes(k) || k == i + 1)
                coarse.bar(c);
        return false;
    }
    path = std::move(result);
    return true;
}

// The best sequence of straight legs along a way, with each corner in the
// best place nearby.
Planner::Path Planner::tighten(const Path &way) {
    if (way.size() < 3)
        return way;
    // Sample the bends more closely than the straight parts.
    const double total = length(way);
    std::vector<size_t> kept{0};
    const double spacing = std::max(total / 160, 2 * fine.cellMetres());
    OGRLineString line;
    for (auto p : way)
        line.addPoint(p.longitude, p.latitude);
    std::set<std::pair<double, double>> bends;
    if (const std::unique_ptr<OGRGeometry> simple(line.Simplify(2 * coarse.cellMetres() / degree)); simple)
        for (const auto &p : *simple->toLineString())
            bends.emplace(p.getX(), p.getY());
    double since = 0;
    for (size_t i = 1; i + 1 < way.size(); ++i) {
        since += metres(way[i - 1], way[i]);
        if (since >= spacing || (bends.size() < 400 && bends.contains({way[i].longitude, way[i].latitude}))) {
            kept.push_back(i);
            since = 0;
        }
    }
    kept.push_back(way.size() - 1);
    // Every part of the way itself has to stay available.
    for (size_t i = 1; i < kept.size();)
        if (kept[i] - kept[i - 1] > 1 && !(cost(way[kept[i - 1]], way[kept[i]]) < unknown))
            kept.insert(kept.begin() + i, std::midpoint(kept[i - 1], kept[i]));
        else
            ++i;
    std::vector<double> sum(kept.size(), unknown);
    std::vector<size_t> from(kept.size());
    sum[0] = 0;
    std::vector<std::pair<double, size_t>> order;
    for (size_t j = 1; j < kept.size() && !stop.stop_requested(); ++j) {
        // The part of the way itself first, and then what could be the best.
        // The rest is often not worth a look.
        const auto b = way[kept[j]];
        order.assign(1, {0., j - 1});
        for (size_t i = 0; i + 1 < j; ++i)
            order.emplace_back(sum[i] + (i ? corner : 0) + metres(way[kept[i]], b), i);
        std::sort(order.begin() + 1, order.end());
        for (const auto &[least, i] : order) {
            if (!(least < sum[j]))
                break;
            const double before = sum[i] + (i ? corner : 0);
            if (const double price = before + cost(way[kept[i]], b, sum[j] - before); price < sum[j])
                sum[j] = price, from[j] = i;
        }
    }
    if (!(sum.back() < unknown))
        return way;
    Path path;
    for (size_t j = kept.size() - 1;; j = from[j]) {
        path.push_back(way[kept[j]]);
        if (!j)
            break;
    }
    std::ranges::reverse(path);

    const auto price = [&](GeoPosition a, GeoPosition b, GeoPosition c, double limit = unknown) {
        limit -= turn(a, b, c);
        const double first = cost(a, b, limit - metres(b, c));
        return first < unknown ? first + cost(b, c, limit - first) + turn(a, b, c) : unknown;
    };
    // Move each corner to where its legs cost least, and drop those that do
    // not pay for themselves.
    const auto settle = [&](GeoPosition a, GeoPosition &b, GeoPosition c, double first) {
        double best = price(a, b, c);
        const double east = std::max(.1, std::cos(b.latitude * std::numbers::pi / 180));
        for (double step = first; step >= fine.cellMetres() / 2;) {
            bool moved = false;
            for (int i = 0; i < 8; ++i) {
                const double angle = i * std::numbers::pi / 4;
                const GeoPosition other{b.latitude + std::cos(angle) * step / degree,
                                        b.longitude + std::sin(angle) * step / (degree * east)};
                if (metres(a, other) + metres(other, c) + corner >= best)
                    continue;
                if (const double cost = price(a, other, c, best); cost < best - .01)
                    best = cost, b = other, moved = true;
            }
            if (!moved)
                step /= 2;
        }
        return best;
    };
    // Look again only at what has changed.
    std::set<std::vector<double>> looked;
    const auto fresh = [&](size_t first, size_t count) {
        std::vector<double> key;
        for (size_t i = first; i < first + count; ++i)
            key.insert(key.end(), {path[i].latitude, path[i].longitude});
        return looked.insert(std::move(key)).second;
    };
    for (int round = 0; round < 8 && path.size() > 2 && !stop.stop_requested(); ++round) {
        const auto before = path;
        for (size_t i = 1; i + 1 < path.size(); ++i)
            if (fresh(i - 1, 3)) {
                settle(path[i - 1], path[i], path[i + 1],
                       std::min({2000., metres(path[i - 1], path[i]) / 2, metres(path[i], path[i + 1]) / 2}));
                fresh(i - 1, 3);
            }
        for (size_t i = 1; i + 1 < path.size();) {
            if (cost(path[i - 1], path[i + 1]) <= price(path[i - 1], path[i], path[i + 1])) {
                path.erase(path.begin() + i);
                continue;
            }
            // One corner in place of two.
            if (i + 2 < path.size() && fresh(i - 1, 4)) {
                const double both = price(path[i - 1], path[i], path[i + 1]) - cost(path[i], path[i + 1]) +
                                    price(path[i], path[i + 1], path[i + 2]);
                auto single = between(path[i], path[i + 1], .5);
                const double reach = std::max(50., metres(path[i], path[i + 1]));
                bool shorter = false;
                for (auto candidate : {path[i], path[i + 1], single})
                    if (price(path[i - 1], candidate, path[i + 2]) < unknown &&
                        settle(path[i - 1], candidate, path[i + 2], reach) < both) {
                        path[i] = candidate;
                        shorter = true;
                        break;
                    }
                if (shorter) {
                    path.erase(path.begin() + i + 1);
                    continue;
                }
            }
            ++i;
        }
        if (path == before)
            break;
    }
    return path;
}

bool Planner::leg(GeoPosition a, GeoPosition b, Path &path) {
    const double straight = metres(a, b);
    if (const double price = cost(a, b); price <= 1.02 * straight + corner) {
        path = {a, b};
        return true;
    }
    if (exits(a, b).sealed || exits(b, a).sealed)
        return false;
    // No way is shorter than one through every cell with some water.
    Lane around;
    const double least = lane(a, b, true, around);
    if (!(least < unknown))
        return false;
    double known = lane(a, b, false, around);
    constexpr double detour = 1.1;
    if (known < unknown && known > detour * least + 1000)
        shorter(a, b, around, known / detour);
    auto reach = known < unknown ? Reach::lane : Reach::open;
    bool open = reach == Reach::open;
    int tries = 0;
    while (usable() && !stop.stop_requested()) {
        Lane everywhere;
        if (rough(a, b, open ? everywhere : around, reach == Reach::hopeful, path) < unknown) {
            // Look for another way close to this one, before starting afresh.
            if (open) {
                around.cells.clear();
                for (auto p : path)
                    around.add(wide.cell(p));
                open = false;
            }
            if (refine(path)) {
                path = tighten(path);
                return true;
            }
            // The passages that are left are narrow, and none has worked.
            if (++tries < (reach == Reach::hopeful ? 3 : 40))
                continue;
            return false;
        }
        if (open || reach == Reach::lane) {
            if (reach == Reach::hopeful || (reach == Reach::open && !thorough))
                return false;
            reach = reach == Reach::lane ? Reach::open : Reach::hopeful;
        }
        open = true;
    }
    return false;
}

bool Planner::propose(Path &path, bool all) {
    thorough = all;
    path = {given.front()};
    if (!usable())
        return false;
    for (size_t i = 1; i < points.size(); ++i) {
        Path part;
        if (!leg(points[i - 1], points[i], part))
            return false;
        std::ranges::transform(part.begin() + 1, part.end(), std::back_inserter(path), [this](auto p) { return world(p); });
    }
    return usable();
}

bool Planner::leaves(GeoPosition p, double distance) {
    const auto from = exits(p);
    std::vector<Front::Seed> seeds;
    for (const auto &[cell, door] : from.doors)
        seeds.push_back({cell, door.cost});
    Front front(coarse, [this](const auto &look) { return coarsePrice(look, false); });
    bool found = false;
    front.run(seeds, {}, within(400'000), stop, [&](Cell c, double, double) {
        found = metres(coarse.centre(c), p) > distance;
        return !found;
    });
    expanded += front.expanded();
    return found;
}

Planner::Path Planner::nearby(GeoPosition p, double farthest) {
    p = local(p);
    constexpr size_t enough = 6;
    constexpr double apart = 40;
    const auto middle = fine.cell(p);
    std::vector<std::pair<double, GeoPosition>> found;
    Path tried, result;
    const auto open = [&](Cell c) {
        const auto look = fine.look(c);
        if (const auto at = fine.centre(c); look.open && look.room > 1)
            found.emplace_back(metres(p, at), at);
    };
    // Square rings. Positions in a corner of one can be farther away than some
    // of the next ones.
    for (int ring = 0; usable() && result.size() < enough && !stop.stop_requested(); ++ring) {
        const double near = ring * fine.cellMetres() * .95;
        for (int i = -ring; i <= ring; ++i) {
            for (int side : {-ring, ring})
                open({middle.x + i, middle.y + side});
            for (int side : {-ring, ring})
                if (std::abs(i) < ring)
                    open({middle.x + side, middle.y + i});
        }
        std::ranges::sort(found, {}, [](const auto &f) { return f.first; });
        size_t used = 0;
        for (; used < found.size() && result.size() < enough && found[used].first <= std::min(near, farthest); ++used)
            if (const auto at = found[used].second;
                std::ranges::all_of(tried, [&](auto other) { return metres(other, at) > apart; })) {
                tried.push_back(at);
                if (leaves(at, 1000))
                    result.push_back(at);
            }
        found.erase(found.begin(), found.begin() + used);
        if (near > farthest)
            break;
    }
    std::ranges::transform(result, result.begin(), [this](auto at) { return world(at); });
    return result;
}

void Planner::refresh(const ChartShapes::Shape &shape) {
    for (auto *map : {&wide, &coarse, &fine})
        map->refresh(shape.outline.box, shape.around);
}

std::optional<Planner::Closure> Planner::close(const FeatureId &id) {
    const auto *shape = shapes.reject(id);
    if (!shape)
        return {};
    refresh(*shape);
    return Closure{shape, coarse.bars()};
}
std::optional<Planner::Closure> Planner::close(std::span<const GeoPosition> way) {
    OGRLineString line;
    for (auto p : way)
        line.addPoint(p.longitude, p.latitude);
    std::vector<std::uint8_t> wkb(line.WkbSize());
    if (static_cast<const OGRGeometry &>(line).exportToWkb(wkbNDR, wkb.data()) != OGRERR_NONE)
        return {};
    const auto *shape = shapes.reject(wkb, 0, 1);
    if (!shape)
        return {};
    refresh(*shape);
    return Closure{shape, coarse.bars()};
}
void Planner::open(const Closure &closure) {
    shapes.withdraw(closure.shape);
    refresh(*closure.shape);
    coarse.unbar(closure.bars);
}

double Planner::free(GeoPosition p, double east, double north, double limit) {
    const double scale = std::max(.02, std::cos(p.latitude * std::numbers::pi / 180));
    for (double at = 0; at < limit;) {
        const GeoPosition here{p.latitude + north * at / degree, p.longitude + east * at / (degree * scale)};
        if (const auto look = coarse.look(coarse.cell(here)); look.open && look.room > 3) {
            at += (look.room - 1.42) * coarse.cellMetres();
            continue;
        }
        const auto look = fine.look(fine.cell(here));
        if (!look.open)
            return at;
        at += std::max(.5, look.room - 1.42) * fine.cellMetres();
    }
    return limit;
}

std::vector<Planner::Path> Planner::gates(const Path &way) {
    struct Gate {
        double cost, width;
        Path line;
    };
    std::vector<Gate> found;
    auto path = way;
    std::ranges::transform(path, path.begin(), [this](auto p) { return local(p); });
    const double total = length(path), step = std::max(total / 24, 2 * narrow);
    const double farthest = std::clamp(total / 2, 500., 20'000.);
    // The least that the way between two points costs beside some closed cells.
    auto &map = total < 10'000 ? coarse : wide;
    const auto least = [&](size_t leg, const std::set<Cell, ByPlace> &shut) {
        Front front(map, [this](const auto &l) { return l.open || l.mixed ? 1. + extra(l) : 0.; },
                    [&](Cell c) { return !shut.contains(c); });
        const Front::Seed seed{map.cell(points[leg - 1]), 0};
        const auto end = map.cell(points[leg]);
        double cost = unknown;
        front.run({&seed, 1}, dijkstra ? nullptr : front.towards(points[leg]), within(1'000'000), stop, [&](Cell c, double sum, double) {
            if (std::abs(c.x - end.x) > 1 || std::abs(c.y - end.y) > 1)
                return true;
            cost = sum;
            return false;
        });
        expanded += front.expanded();
        return cost;
    };
    std::vector<double> usual;
    for (size_t i = 1; i < points.size(); ++i)
        usual.push_back(least(i, {}));
    size_t leg = 1;
    for (size_t i = 1; i < path.size() && usable() && !stop.stop_requested(); ++i) {
        const auto a = path[i - 1], b = path[i];
        const double whole = metres(a, b), scale = std::cos(a.latitude * std::numbers::pi / 180);
        const double east = (b.longitude - a.longitude) * scale * degree / whole, north = (b.latitude - a.latitude) * degree / whole;
        // Dangers are close where the way turns.
        const int count = whole > 0 ? int(std::ceil(whole / step)) : 0;
        for (int k = i > 1 ? 0 : 1; k < count; ++k) {
            const auto p = between(a, b, double(k) / count);
            if (std::ranges::any_of(points, [&](auto end) { return metres(p, end) < 4 * narrow; }))
                continue;
            const double left = free(p, -north, east, farthest), right = free(p, north, -east, farthest);
            if (left >= farthest && right >= farthest)
                continue;
            const auto at = [&](double beside) {
                return GeoPosition{p.latitude + east * beside / degree, p.longitude - north * beside / (degree * scale)};
            };
            // Only something that this map shows can have another side.
            const auto solid = [&](double beside) {
                for (int n = 1; n <= 3; ++n)
                    if (const auto look = map.look(map.cell(at(beside + std::copysign(n * map.cellMetres(), beside)))); !look.open && !look.mixed)
                        return true;
                return false;
            };
            if (!(left < farthest && solid(left)) && !(right < farthest && solid(-right)))
                continue;
            const double beyond = 2 * fine.cellMetres();
            Gate gate{0, left + right, {at(left + beyond), at(-right - beyond)}};
            std::set<Cell, ByPlace> shut;
            const int cells = int(std::ceil(4 * metres(gate.line[0], gate.line[1]) / map.cellMetres()));
            for (int n = 0; n <= cells; ++n)
                shut.insert(map.cell(between(gate.line[0], gate.line[1], double(n) / std::max(1, cells))));
            gate.cost = least(leg, shut) - usual[leg - 1];
            if (gate.cost < unknown)
                found.push_back(std::move(gate));
        }
        if (leg + 1 < points.size() && b == points[leg])
            ++leg;
    }
    // Gates on the same channel lead to the same way around.
    std::ranges::sort(found, {}, [](const Gate &gate) { return std::pair{gate.cost, gate.width}; });
    std::vector<Path> result;
    double last = -unknown;
    for (auto &gate : found)
        if (gate.cost > last + .1 * map.cellMetres()) {
            last = gate.cost;
            result.push_back(std::move(gate.line));
        }
    return result;
}

bool Planner::learn(std::span<const Conflict> conflicts) {
    if (!usable() || conflicts.empty())
        return false;
    bool learned = false;
    for (const auto &conflict : conflicts) {
        const ChartShapes::Shape *shape{};
        int around = 1;
        if (conflict.feature) {
            const auto &f = *conflict.feature;
            auto &times = seen[f.id.source + '\n' + f.id.member + '\n' + f.id.type + '\n' + f.id.sourceId];
            if (++times > 5)
                continue;
            around = times;
            shape = shapes.reject(f.geometryWkb, generalized(f) ? ChartShapes::rank(f.chart) : std::uint8_t(0), around);
        }
        // Where a chart of a larger scale ends, its neighbour counts again.
        if (conflict.position && (!conflict.feature || (generalized(*conflict.feature) && around > 1))) {
            const OGRPoint at(conflict.position->longitude, conflict.position->latitude);
            std::array<std::uint8_t, 21> wkb{};
            if (static_cast<const OGRGeometry &>(at).exportToWkb(wkbNDR, wkb.data()) == OGRERR_NONE) {
                const auto *mark = shapes.reject(wkb, 0, int(std::ceil(around * 2 * narrow / fine.cellMetres())));
                if (mark) {
                    refresh(*mark);
                    learned = true;
                }
            }
        }
        if (shape) {
            refresh(*shape);
            learned = true;
        }
    }
    return learned;
}
} // namespace chart_api::chart::routing
