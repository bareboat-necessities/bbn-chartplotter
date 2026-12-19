// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace chart {
#if defined(__aarch64__) || defined(_M_ARM64)
inline constexpr unsigned nativeFeatureShards = 4;
#elif defined(__x86_64__) || defined(_M_X64)
inline constexpr unsigned nativeFeatureShards = 8;
#else
inline constexpr unsigned nativeFeatureShards = 1;
#endif

struct FeatureRegion {
    std::string key;
    double longitude, latitude;
    std::uint64_t weight;
};

// Order neighbouring centres along a Morton curve. Make several contiguous
// runs per writer so a geographically ordered import can keep writers busy.
// Assign the heaviest runs first, respecting load from previous catalogues.
template<class Assign>
void partitionFeatures(std::vector<FeatureRegion> cells, std::vector<double> load, Assign assign) {
    if (load.empty()) throw std::invalid_argument("No feature shards");
    if (cells.empty()) return;
    const auto spread = [](std::uint32_t x) {
        x = (x | x << 8) & 0x00ff00ffu;
        x = (x | x << 4) & 0x0f0f0f0fu;
        x = (x | x << 2) & 0x33333333u;
        return (x | x << 1) & 0x55555555u;
    };
    const auto key = [&](const FeatureRegion& c) {
        return spread(static_cast<unsigned>((c.longitude + 180.) * (65535. / 360.))) |
              (spread(static_cast<unsigned>((c.latitude + 90.) * (65535. / 180.))) << 1);
    };
    double total{};
    for (const auto& c : cells) {
        if (!(std::abs(c.longitude) <= 180 && std::abs(c.latitude) <= 90 && c.weight))
            throw std::invalid_argument("Invalid feature region");
        total += c.weight;
    }
    std::sort(cells.begin(), cells.end(), [&](const auto& a, const auto& b) {
        return std::pair{key(a), std::string_view(a.key)} < std::pair{key(b), std::string_view(b.key)};
    });
    struct Run { std::size_t begin, end; double weight; };
    std::vector<Run> runs;
    const double target = total / (load.size() * 8);
    for (std::size_t i = 0; i < cells.size();) {
        Run run{i, i, 0};
        do { run.weight += cells[i++].weight; }
        while (i < cells.size() && run.weight + cells[i].weight <= target);
        run.end = i;
        runs.push_back(run);
    }
    std::stable_sort(runs.begin(), runs.end(), [](auto a, auto b) { return a.weight > b.weight; });
    for (const auto& run : runs) {
        const auto least = std::min_element(load.begin(), load.end());
        for (auto i = run.begin; i < run.end; ++i) assign(cells[i], static_cast<unsigned>(least - load.begin()));
        *least += run.weight;
    }
}
} // namespace chart
