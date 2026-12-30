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

struct ByPlace {
    bool operator()(Cell a, Cell b) const { return std::pair{a.y, a.x} < std::pair{b.y, b.x}; }
};
bool inside(const GeoBounds &box, GeoPosition p) {
    return p.longitude >= box.west && p.longitude <= box.east && p.latitude >= box.south && p.latitude <= box.north;
}
} // namespace

// The way to each cell of a map, weighted by a price per metre. The front moves
// at the same speed in every direction, so the grid does not favour its axes.
class Planner::Front {
public:
    struct Seed {
        Cell cell;
        double cost{};
    };
    using Price = std::function<double(const WaterMap::Look &)>;
    // What it costs in all to come to an open cell from others that leave a
    // doubt, infinite if there is no way.
    using Proof = std::function<double(Cell)>;

    // Stay within the cells of an optional region. Without a proof, partly open
    // cells are as good as others.
    Front(WaterMap &map, Price price, std::function<bool(Cell)> region = {}, Proof proof = {})
        : map(map), price(std::move(price)), region(std::move(region)), proof(std::move(proof)), side(map.blockSide()),
          blocks(map.blockCount()) {}

    // At least this many metres from a cell to a target.
    std::function<double(Cell)> towards(GeoPosition target) const {
        const auto end = map.cell(target);
        const double hy = map.cellMetres(), width = map.east(std::clamp(end.y, 0, map.rows() - 1));
        return [this, end, hy, width](Cell c) {
            const double x = (c.x - end.x) * std::min(width, map.east(c.y)), y = (c.y - end.y) * hy;
            return std::sqrt(x * x + y * y);
        };
    }

    // Spread from the seeds, or on from where the last run has ended. `ahead`
    // never overestimates the rest of the way to the target, and may know more
    // when it is asked again. `reached` gets each cell when its way is final,
    // and ends the search with false. False if that did not happen.
    bool run(std::span<const Seed> seeds, const std::function<double(Cell)> &ahead, size_t limit, std::stop_token stop,
             const std::function<bool(Cell, double cost, double least)> &reached) {
        guess = &ahead;
        for (const auto &seed : seeds)
            if (map.contains(seed.cell))
                if (auto &node = at(seed.cell); seed.cost < node.cost)
                    push(seed.cell, node, seed.cost);
        while (!queue.empty()) {
            const auto [least, c] = queue.top();
            queue.pop();
            auto &here = at(c);
            if (here.done || !(here.cost < unknown))
                continue;
            if (const auto now = float(here.cost + (ahead ? ahead(c) : 0.)); now > least + float(map.cellMetres())) {
                queue.push({now, c});
                continue;
            }
            if (here.claimed) {
                const double cost = proof(c);
                if (!(cost < unknown)) {
                    if (stop.stop_requested())
                        return false;
                    continue;
                }
                const bool later = cost > here.cost + map.cellMetres();
                here.claimed = false, here.proven = true, here.cost = float(cost);
                if (later) {
                    push(c, here, cost);
                    continue;
                }
            }
            here.done = true;
            spread(c, here);
            if (!reached(c, here.cost, least))
                return true;
            if (++count >= limit)
                return false;
            if (count % 4096 == 0) {
                if (stop.stop_requested() || !map.usable())
                    return false;
                std::this_thread::yield();
            }
        }
        exhausted = true;
        return false;
    }
    // Look at some cells again after a change of the map.
    void forget(std::span<const Cell> cells) {
        for (const auto c : cells)
            at(c) = {};
        for (const auto c : cells)
            for (int y = -1; y <= 1; ++y)
                for (int x = -1; x <= 1; ++x)
                    if (const Cell n{c.x + x, c.y + y}; settled(n) < unknown)
                        spread(n, at(n));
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
    // A cell before this one, if it is not a seed. It is farther away in open
    // water, where eight directions are too few to follow a slight bend.
    std::optional<Cell> before(Cell c) {
        std::optional<Cell> best;
        double steepest = 0;
        const auto &here = at(c);
        const double hx = map.east(c.y), hy = map.cellMetres();
        const auto consider = [&](Cell n) {
            const double slope = (here.cost - settled(n)) / std::hypot((n.x - c.x) * hx, (n.y - c.y) * hy);
            if (slope > steepest)
                steepest = slope, best = n;
        };
        const int far = here.close ? 1 : int((map.look(c).room - 1) / 1.42);
        for (int i = -far; far > 1 && i < far; ++i)
            for (const Cell n : {Cell{c.x + i, c.y - far}, {c.x + far, c.y + i}, {c.x - i, c.y + far}, {c.x - far, c.y - i}})
                consider(n);
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const Cell n{c.x + x, c.y + y};
                if (!(x || y) || !(settled(n) < unknown))
                    continue;
                if (x && y && here.corner != corner(x, y) && !(open({n.x, c.y}) && open({c.x, n.y})))
                    continue;
                if (const auto &node = at(n); proof && (!(here.claimed || certain(node, here)) || shut(c, here, n, node)))
                    continue;
                consider(n);
            }
        return best;
    }
    // From the seed that leads to a settled cell.
    std::vector<Cell> way(Cell c) {
        std::vector<Cell> cells{c};
        while (const auto next = before(cells.back()))
            cells.push_back(*next);
        std::ranges::reverse(cells);
        return cells;
    }

private:
    struct Node {
        float cost{std::numeric_limits<float>::infinity()};
        // Not known yet if negative.
        float weight{-1};
        bool done{};
        // Partly open. Touched by something closed, or next to such a cell.
        bool doubtful{}, touched{}, close{};
        // The cost relies on doubtful cells, and it has turned out to be right.
        bool claimed{}, proven{};
        // The cell before this one touches it only there.
        std::int8_t corner{};
    };
    struct Item {
        float least;
        Cell cell;
        bool operator>(const Item &other) const { return least > other.least; }
    };

    static std::int8_t corner(int x, int y) { return std::int8_t(2 * y + x); }
    Node &at(Cell c) {
        auto &block = blocks[map.blockOf(c)];
        if (!block)
            block = std::make_unique<Node[]>(size_t(side) * side);
        return block[map.within(c)];
    }
    double value(Node &node, Cell c) {
        if (region && !region(c))
            return 0;
        if (node.weight < 0) {
            const auto look = map.look(c);
            node.weight = float(price(look));
            node.doubtful = !look.open, node.touched = look.room < 1, node.close = look.room < 2;
        }
        return node.weight;
    }
    bool open(Cell c) { return map.contains(c) && value(at(c), c) > 0; }
    // Whether an open cell can count on the one before it. Something in one of
    // them can lie between the two.
    static bool certain(const Node &from, const Node &to) {
        return to.doubtful || !(from.doubtful || from.touched || to.touched);
    }
    bool shut(Cell a, const Node &one, Cell b, const Node &other) const {
        return one.close && other.close && map.apart(a, b);
    }
    void push(Cell c, Node &node, double cost) {
        node.cost = float(cost);
        queue.push({float(cost + (*guess ? (*guess)(c) : 0.)), c});
    }
    void spread(Cell c, Node &here) {
        const double hx = map.east(c.y), hy = map.cellMetres();
        // Most cells and their neighbours lie in one block.
        const int u = c.x & (side - 1), v = c.y & (side - 1);
        const bool inside = u > 1 && v > 1 && u < side - 2 && v < side - 2;
        const auto node = [&](int x, int y) -> Node * {
            if (inside)
                return &(&here)[y * side + x];
            const Cell n{c.x + x, c.y + y};
            return map.contains(n) ? &at(n) : nullptr;
        };
        const auto links = [&](const Node &from, Cell a, const Node &to, Cell b) {
            return !proof || (certain(from, to) && !shut(a, from, b, to));
        };
        const auto arrive = [&](Cell n, Node &to, double cost, std::int8_t corner) {
            if (!(float(cost) < to.cost))
                return;
            to.claimed = false, to.corner = corner;
            push(n, to, cost);
        };
        const auto claim = [&](Cell n, Node &to, double cost) {
            if (certain(here, to) || to.proven || shut(c, here, n, to) || !(float(cost) < to.cost))
                return;
            to.claimed = true;
            push(n, to, cost);
        };
        bool open[4]{};
        constexpr Cell axes[]{{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
        for (int i = 0; i < 4; ++i) {
            const auto [x, y] = axes[i];
            const Cell n{c.x + x, c.y + y};
            auto *to = node(x, y);
            const double weight = to ? value(*to, n) : 0;
            if (!(weight > 0))
                continue;
            open[i] = true;
            if (to->done)
                continue;
            if (!links(here, c, *to, n)) {
                claim(n, *to, here.cost + (x ? hx : hy) * weight);
                continue;
            }
            const auto cost = [&](int dx, int dy) -> double {
                const auto *from = node(x + dx, y + dy);
                return from && from->done && links(*from, {n.x + dx, n.y + dy}, *to, n) ? from->cost : unknown;
            };
            const double a = std::min(cost(-1, 0), cost(1, 0)), b = std::min(cost(0, -1), cost(0, 1));
            double best = std::min(a + hx * weight, b + hy * weight);
            if (a < unknown && b < unknown) {
                // Both neighbours lie on one plane wave.
                const double p = 1 / (hx * hx), q = 1 / (hy * hy), sum = p * a + q * b;
                const double root = sum * sum - (p + q) * (p * a * a + q * b * b - weight * weight);
                if (root >= 0)
                    if (const double t = (sum + std::sqrt(root)) / (p + q); t >= std::max(a, b))
                        best = std::min(best, t);
            }
            arrive(n, *to, best, 0);
        }
        const double diagonal = std::sqrt(hx * hx + hy * hy);
        for (int i = 0; i < 4; ++i) {
            if (!open[i] || !open[(i + 1) % 4])
                continue;
            const int x = axes[i].x + axes[(i + 1) % 4].x, y = axes[i].y + axes[(i + 1) % 4].y;
            const Cell n{c.x + x, c.y + y};
            auto *to = node(x, y);
            if (!to || to->done)
                continue;
            const double weight = value(*to, n), best = here.cost + diagonal * weight;
            if (!(weight > 0))
                continue;
            if (!links(here, c, *to, n)) {
                claim(n, *to, best);
            } else {
                arrive(n, *to, best, corner(-x, -y));
            }
        }
    }

    WaterMap &map;
    Price price;
    std::function<bool(Cell)> region;
    Proof proof;
    int side;
    std::vector<std::unique_ptr<Node[]>> blocks;
    std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
    const std::function<double(Cell)> *guess{};
    size_t count{};
    bool exhausted{};
};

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

// About how far it is from anywhere to one end of a leg, through every cell of
// the wide map with some water. A wide cell costs no more than any coarse one in
// it. The front spreads as far as somebody asks. The one that asks needs its
// neighbourhood for a good measure of the distance, and follows a perfect guess
// too closely for that. So stay a little below.
struct Planner::Rest {
    // Cells of the coarse map along one of the wide map.
    static constexpr int ratio = 4;

    WaterMap &wide, &coarse;
    // On the coarse map.
    Cell start, end;
    double whole;
    // The share of the straight line to count on. It is exact, so a long leg
    // can do with a smaller margin.
    double trust;
    Front front;
    std::function<double(Cell)> back;
    std::vector<Front::Seed> seeds;
    std::stop_token stop;
    size_t limit;
    // No cell that is still missing lies on a shorter way.
    double known{};

    Rest(Planner &p, GeoPosition from, GeoPosition to)
        : wide(p.wide), coarse(p.coarse), start(coarse.cell(from)), end(coarse.cell(to)), whole(metres(from, to)),
          trust(1 - std::clamp(20 * coarse.cellMetres() / whole, .01, .05)),
          front(p.wide, [&p](const auto &l) { return l.open || l.mixed ? 1. + p.extra(l) : 0.; }), back(front.towards(from)),
          stop(p.stop), limit(p.within(4'000'000)) {
        // The end can lie in narrow water.
        const auto middle = wide.cell(to);
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const Cell c{middle.x + x, middle.y + y};
                seeds.push_back({c, metres(to, wide.centre(c))});
            }
    }
    double operator()(Cell c) {
        const auto apart = [&, hx = coarse.east(c.y), hy = coarse.cellMetres()](Cell other) {
            const double x = (c.x - other.x) * hx, y = (c.y - other.y) * hy;
            return std::sqrt(x * x + y * y);
        };
        const double straight = trust * apart(end);
        const Cell middle{c.x / ratio, c.y / ratio};
        // The front has passed this cell and those around it.
        const auto ready = [&] {
            const double cost = front.settled(middle);
            return cost < unknown && known > cost + back(middle) + 2 * wide.cellMetres();
        };
        if (!front.sealed() && !ready()) {
            const double enough = known + 5 * wide.cellMetres() + .01 * whole;
            front.run(seeds, back, front.expanded() + limit, stop, [&](Cell, double, double least) {
                known = std::max(known, least);
                return least < enough && !ready();
            });
        }
        // Between the middle of this wide cell and those of the next ones.
        if (const double here = front.settled(middle); here < unknown) {
            const double x = (c.x % ratio + .5) / ratio - .5, y = (c.y % ratio + .5) / ratio - .5;
            const auto cost = [&](int u, int v) {
                const double there = front.settled({middle.x + u, middle.y + v});
                return there < unknown ? there : here;
            };
            const int u = x < 0 ? -1 : 1, v = y < 0 ? -1 : 1;
            const double beside = std::lerp(here, cost(u, 0), std::abs(x)), beyond = std::lerp(cost(0, v), cost(u, v), std::abs(x));
            return std::max(straight, .95 * std::lerp(beside, beyond, std::abs(y)));
        }
        return front.sealed() ? straight : std::max(straight, .95 * (known - apart(start)));
    }
};

// Several cells to each side of the vessel, but no more than half of those to
// which a map knows the distance to a danger.
static double fineCell(double narrow, double coarse) {
    return std::clamp(narrow / 4, 3., std::max(coarse / 2, narrow / 8));
}

Planner::Planner(Queries &q, const RoutingRequest &request, Path way, std::stop_token stopping, bool sketch)
    : stop(stopping), points(unrolled(way)), given(std::move(way)), narrow(straightRadius(request.vessel)),
      size(std::clamp(length(points) / 500, 25., 75.)), budget(16 * request.edgeBudget),
      dijkstra(request.algorithm == RoutingAlgorithm::dijkstra), region(around(points, .5 * length(points) + 30'000)),
      shapes(q, request, points, region, 128 * size, sketch, stopping),
      wide(shapes, region, Rest::ratio * size, {32, 2, true, true}),
      coarse(shapes, region, size, {128, 16, true}), fine(shapes, region, fineCell(narrow, size), {128, 16, false}),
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
double Planner::coarsePrice(const WaterMap::Look &l) const {
    if (!l.open)
        return l.mixed ? 1 + std::max(near, .5) + extra(l) : 0;
    return 1 + std::max(danger((l.room + .3) * size), l.room < 1 ? .2 : 0.) + extra(l);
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

// Cells of the fine map from the one in the middle of a coarse cell to the last
// that can have its centre in there. The two middles are up to half a cell apart.
int Planner::outermost() const {
    return int(coarse.cellMetres() / fine.cellMetres() / 2 + .5);
}

std::optional<Planner::Cell> Planner::anchor(Cell c) {
    const auto [known, fresh] = anchors.try_emplace({c.x, c.y});
    if (!fresh)
        return known->second;
    const auto middle = fine.cell(coarse.centre(c));
    const int half = outermost();
    int closest = std::numeric_limits<int>::max();
    for (int ring = 0; ring <= half && ring * ring < closest; ++ring)
        for (int y = -ring; y <= ring; ++y)
            for (int x = -ring; x <= ring; x += std::abs(y) == ring ? 1 : std::max(1, 2 * ring)) {
                const Cell at{middle.x + x, middle.y + y};
                if (const int apart = x * x + y * y; apart < closest && finePrice(fine.look(at)) > 0 && coarse.cell(fine.centre(at)) == c)
                    closest = apart, known->second = at;
            }
    return known->second;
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
        if (coarse.look(door).open && anchor(door) == c) {
            result.doors[door] = {c, cost};
            first = std::min(first, cost);
        }
        return !result.other && cost <= first + extra;
    });
    result.sealed = result.doors.empty() && !result.other && result.front->sealed();
    expanded += result.front->expanded();
    return result;
}

// Close the coarse map between the water that a front over the fine one has
// filled and any other in a box. Returns the cells to look at again, none if
// there is nothing to close.
std::vector<Planner::Cell> Planner::sever(Front &flood, const GeoBounds &box) {
    enum Water { dry, filled, other };
    std::map<Cell, Water, ByPlace> waters;
    const auto low = coarse.cell({box.south, box.west}), high = coarse.cell({box.north, box.east});
    const int half = outermost();
    for (int y = low.y; y <= high.y; ++y)
        for (int x = low.x; x <= high.x; ++x) {
            const auto look = coarse.look({x, y});
            if (!look.open && !look.mixed)
                continue;
            auto &water = waters[{x, y}] = dry;
            if (look.open) {
                if (const auto at = anchor({x, y}))
                    water = flood.settled(*at) < unknown ? filled : other;
                continue;
            }
            const auto middle = fine.cell(coarse.centre({x, y}));
            for (int v = -half; v <= half && water != other; ++v)
                for (int u = -half; u <= half && water != other; ++u)
                    if (const Cell c{middle.x + u, middle.y + v}; flood.settled(c) < unknown)
                        water = filled;
                    else if (finePrice(fine.look(c)) > 0)
                        water = other;
        }
    std::vector<Cell> changed;
    bool closed = false;
    for (const auto &[c, water] : waters) {
        if (water != filled)
            continue;
        changed.push_back(c);
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const auto next = waters.find({c.x + x, c.y + y});
                if (next == waters.end())
                    continue;
                if (next->second == other && !coarse.apart(c, next->first)) {
                    coarse.bar(c, next->first);
                    closed = true;
                } else if (const auto look = coarse.look(next->first); next->second == dry && (look.open || look.mixed)) {
                    coarse.bar(next->first);
                    changed.push_back(next->first);
                    closed = true;
                }
            }
    }
    return closed ? changed : std::vector<Cell>{};
}

// Look on the fine map for the way to an open cell that a front over the coarse
// one has reached only through cells that are partly open. Returns what it costs
// from the start, or closes the coarse map between the two waters.
double Planner::prove(Front &front, Cell c) {
    const auto settled = [&](Cell at) { return front.settled(at) < unknown && coarse.look(at).open; };
    // Something has to change, or the front would come back in the same way.
    const auto refuse = [&](std::vector<Cell> changed) {
        if (std::ranges::find(changed, c) == changed.end()) {
            coarse.bar(c);
            changed.push_back(c);
        }
        front.forget(changed);
        return unknown;
    };
    const auto from = anchor(c);
    if (!from)
        return refuse({});
    const auto previous = front.before(c);
    if (previous && settled(*previous))
        if (const auto at = anchor(*previous))
            if (const double cost = piece(fine.centre(*at), fine.centre(*from)); cost < unknown)
                return (gaps[{c.x, c.y}] = {*previous, float(front.settled(*previous) + cost), {}}).cost;
    Path run{coarse.centre(c)};
    for (auto last = previous; last; last = front.before(*last)) {
        run.push_back(coarse.centre(*last));
        if (coarse.look(*last).open)
            break;
    }
    // The rest of a long run matters only if its last part holds.
    const double margin = std::max(500., 10 * coarse.cellMetres());
    size_t part = 1;
    for (double far = 0; part < run.size() && far < 2 * margin; ++part)
        far += metres(run[part - 1], run[part]);
    while (true) {
        const std::span nearest(run.data(), part);
        const auto last = coarse.cell(nearest.back());
        const auto box = around(nearest, margin);
        Front flood(fine, [this](const auto &look) { return finePrice(look); }, [&](Cell at) { return inside(box, fine.centre(at)); });
        const Front::Seed seed{*from, 0};
        std::optional<Gap> gap;
        bool holds = false;
        flood.run({&seed, 1}, dijkstra ? nullptr : flood.towards(run.back()), within(400'000), stop, [&](Cell at, double cost, double) {
            const auto large = coarse.cell(fine.centre(at));
            if (settled(large) && anchor(large) == at) {
                gap = {large, float(front.settled(large) + cost), {}};
                for (auto c : flood.way(at))
                    gap->way.push_back(fine.centre(c));
                return false;
            }
            holds = part < run.size() && std::abs(large.x - last.x) <= 1 && std::abs(large.y - last.y) <= 1;
            return !holds;
        });
        expanded += flood.expanded();
        if (gap)
            return (gaps[{c.x, c.y}] = std::move(*gap)).cost;
        if (!holds)
            return refuse(flood.sealed() ? sever(flood, around(nearest, margin - 2 * coarse.cellMetres())) : std::vector<Cell>{});
        part = run.size();
    }
}

// A way over the coarse map, and over the fine one at both ends. False if there
// is none within the limit in metres.
bool Planner::rough(GeoPosition a, GeoPosition b, const std::function<double(Cell)> &ahead, Path &path, double longest) {
    const auto from = exits(a, b);
    if (from.other) {
        path = {a};
        for (auto c : from.front->way(*from.other))
            path.push_back(fine.centre(c));
        path.push_back(b);
        return true;
    }
    const auto to = exits(b, a);
    std::vector<Front::Seed> seeds;
    for (const auto &[cell, door] : from.doors)
        seeds.push_back({cell, door.cost});
    gaps.clear();
    Front front(coarse, [&](const auto &look) { return coarsePrice(look); }, {}, [&](Cell c) { return prove(front, c); });
    // A way within the limit costs less than this even at the highest price. Only
    // one that leads diagonally through partly open cells nearly all along costs
    // more, as it advances in steps along two axes there.
    double best = longest * (1 + std::max(clearance ? 1. : near, .5) + regulated + outside);
    std::optional<Cell> found;
    front.run(seeds, ahead, within(8'000'000), stop, [&](Cell c, double cost, double least) {
        if (const auto door = to.doors.find(c); door != to.doors.end() && cost + door->second.cost < best)
            best = cost + door->second.cost, found = c;
        return least < best;
    });
    expanded += front.expanded();
    if (!found)
        return false;
    // Backwards from the end.
    auto last = *found;
    path = to.way(last, b, fine);
    while (true) {
        const auto at = coarse.look(last).room < 1 ? anchor(last) : std::nullopt;
        path.push_back(at ? fine.centre(*at) : coarse.centre(last));
        if (const auto gap = gaps.find({last.x, last.y}); gap != gaps.end() && float(front.settled(last)) == gap->second.cost) {
            path.insert(path.end(), gap->second.way.begin(), gap->second.way.end());
            last = gap->second.from;
        } else if (const auto next = front.before(last)) {
            last = *next;
        } else {
            break;
        }
    }
    const auto start = from.way(last, a, fine);
    path.insert(path.end(), start.rbegin(), start.rend());
    std::ranges::reverse(path);
    return true;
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
            Front front(fine, [this](const auto &look) { return finePrice(look); },
                        [&](Cell c) { return inside(box, fine.centre(c)); });
            const Front::Seed seed{*from, 0};
            const bool found = front.run({&seed, 1}, dijkstra ? nullptr : front.towards(fine.centre(*to)), within(400'000), stop,
                                         [&](Cell c, double, double) { return !(c == *to); });
            expanded += front.expanded();
            if (found) {
                for (auto c : front.way(*to))
                    result.push_back(fine.centre(c));
                result.push_back(path[j]);
                i = j;
                continue;
            }
            if (const auto bars = coarse.bars(); front.sealed()) {
                sever(front, around(ends, 1000 + 8 * coarse.cellMetres()));
                if (coarse.bars() > bars)
                    return false;
            }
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
Planner::Path Planner::tighten(const Path &rough) {
    if (rough.size() < 3)
        return rough;
    const double total = length(rough);
    const double spacing = std::max(total / 160, 2 * fine.cellMetres());
    Path way{rough.front()};
    for (size_t i = 1; i < rough.size(); ++i)
        for (int k = 1, parts = int(std::ceil(metres(rough[i - 1], rough[i]) / spacing)); k <= parts; ++k)
            way.push_back(k < parts ? between(rough[i - 1], rough[i], double(k) / parts) : rough[i]);
    // Sample the bends more closely than the straight parts.
    std::vector<size_t> kept{0};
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

bool Planner::leg(GeoPosition a, GeoPosition b, Path &path, double longest) {
    const double straight = metres(a, b);
    if (const double price = cost(a, b); price <= 1.02 * straight + corner) {
        path = {a, b};
        return true;
    }
    if (exits(a, b).sealed || exits(b, a).sealed)
        return false;
    Rest rest(*this, a, b);
    const auto ahead = dijkstra ? std::function<double(Cell)>{} : std::ref(rest);
    for (int tries = 0; tries < 100 && usable() && !stop.stop_requested(); ++tries) {
        if (!rough(a, b, ahead, path, longest))
            return false;
        if (refine(path)) {
            path = tighten(path);
            return true;
        }
    }
    return false;
}

bool Planner::propose(Path &path, double longest) {
    path = {given.front()};
    if (!usable())
        return false;
    for (size_t i = 1; i < points.size(); ++i) {
        Path part;
        if (!leg(points[i - 1], points[i], part, longest))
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
    Front front(coarse, [this](const auto &look) { return look.open ? coarsePrice(look) : 0.; });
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
    anchors.clear();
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
