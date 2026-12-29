// Standalone comparison of search heuristics on synthetic, flat water masks.
// Build with g++ -std=c++20 -O3 tests/routing_grid_benchmark.cpp -o grid-bench
// This measures the search kernel only. It does not read or validate charts.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace {
constexpr int width = 1024, height = 768, side = 8, stride = width / side;
constexpr int start = width * (height / 2) + 60, finish = width * (height / 2) + width - 61;
enum Scene { open, island, peninsula, baffles, channel, wall, islands };
enum Algorithm { dijkstra, euclidean, octile, multiscale, weighted, rejectOnly };
using Mask = std::vector<std::uint8_t>;

Mask waterMask(Scene scene) {
    Mask water(width * height, 4);
    for (int i = 0; i < width * height; ++i) {
        const int x = i % width, y = i / width;
        bool dry = !x || !y || x == width - 1 || y == height - 1;
        switch (scene) {
        case open: break;
        case island: dry |= std::hypot(x - 512, y - 384) < 156; break;
        case peninsula: dry |= x > 460 && x < 560 && y < 694; break;
        case baffles: dry |= (x > 288 && x < 320 && y > 162) || (x > 658 && x < 700 && y < 645); break;
        case channel: dry |= x > 110 && x < 900 && std::abs(y - 384 - 190 * std::sin((x - 110) * .016)) > 42; break;
        case wall: dry |= x > 444 && x < 480; break;
        case islands: dry |= x > 135 && x < 885 && std::hypot((x - 150) % 110 - 55, y % 125 - 64) < 45; break;
        }
        if (dry) water[i] = 0;
    }
    for (int distance = 1; distance <= 3; ++distance)
        for (int i = width + 1; i < (height - 1) * width - 1; ++i)
            if (water[i] == 4)
                for (int dy : {-width, 0, width})
                    for (int dx : {-1, 0, 1})
                        if (water[i + dy + dx] == distance - 1) water[i] = distance;
    return water;
}

int block(int i) { return (i / width / side) * stride + i % width / side; }

std::vector<int> blockDistances(const Mask& water) {
    std::vector<int> distance(width * height / side / side, -1);
    for (int i = 0; i < width * height; ++i)
        if (water[i]) distance[block(i)] = -2;
    std::vector<int> queue{block(finish)};
    distance[queue.front()] = 0;
    for (std::size_t n = 0; n < queue.size(); ++n) {
        const int u = queue[n];
        for (int dy : {-stride, 0, stride})
            for (int dx : {-1, 0, 1}) {
                if (u % stride + dx < 0 || u % stride + dx >= stride) continue;
                const int v = u + dx + dy;
                if (v >= 0 && v < int(distance.size()) && distance[v] == -2) {
                    distance[v] = distance[u] + 1;
                    queue.push_back(v);
                }
            }
    }
    return distance;
}

struct Result {
    float cost;
    int expanded;
};

Result search(const Mask& water, Algorithm algorithm) {
    std::vector<int> distance;
    if (algorithm == multiscale || algorithm == weighted || algorithm == rejectOnly) {
        distance = blockDistances(water);
        if (distance[block(start)] < 0) return {-1, 0};
    }
    const auto estimate = [&](int i) {
        if (algorithm == dijkstra) return 0.;
        const int x = std::abs(i % width - finish % width), y = std::abs(i / width - finish / width);
        if (algorithm == euclidean) return .98 * std::hypot(x, y);
        double bound = std::max(x, y) + (std::sqrt(2.) - 1) * std::min(x, y);
        if (algorithm == multiscale || algorithm == weighted)
            bound = std::max(bound, double((distance[block(i)] - 1) * side + 1));
        return bound * (algorithm == weighted ? 1.2 : 1.);
    };
    using Item = std::pair<float, int>;
    std::vector<float> cost(water.size(), std::numeric_limits<float>::infinity());
    std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
    cost[start] = 0;
    queue.emplace(estimate(start), start);
    int expanded = 0;
    while (!queue.empty()) {
        const auto [price, i] = queue.top();
        queue.pop();
        if (price > float(cost[i] + estimate(i))) continue;
        ++expanded;
        if (i == finish) return {cost[i], expanded};
        for (int dy : {-width, 0, width})
            for (int dx : {-1, 0, 1}) {
                const int j = i + dx + dy;
                if (!water[j] || cost[j] <= cost[i]) continue;
                constexpr double penalty[]{0, 2.5, 1.7, 1.3, 1.};
                const auto next = float(cost[i] + (dx && dy ? std::sqrt(2.) : 1.) * penalty[water[j]]);
                if (next < cost[j]) {
                    cost[j] = next;
                    queue.emplace(next + estimate(j), j);
                }
            }
    }
    return {-1, expanded};
}
} // namespace

int main() {
    constexpr std::array scenes{"open", "island", "peninsula", "baffles", "channel", "wall", "islands"};
    constexpr std::array algorithms{"dijkstra", "euclidean", "octile", "multiscale", "weighted", "reject-only"};
    std::puts("scene algorithm median_ms expanded cost");
    for (auto scene : {open, island, peninsula, baffles, channel, wall, islands}) {
        const auto water = waterMask(scene);
        float reference{};
        for (auto algorithm : {dijkstra, euclidean, octile, multiscale, weighted, rejectOnly}) {
            std::array<double, 3> samples{};
            Result result{};
            for (auto& time : samples) {
                const auto before = std::chrono::steady_clock::now();
                result = search(water, algorithm);
                time = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
            }
            std::ranges::sort(samples);
            std::printf("%s %s %.2f %d %.4f\n", scenes[scene], algorithms[algorithm], samples[1],
                        result.expanded, result.cost);
            if (algorithm == dijkstra) reference = result.cost;
            if ((result.cost < 0) != (scene == wall)) return 1;
            if (algorithm != weighted && std::abs(reference - result.cost) > .01) return 1;
        }
    }
}
