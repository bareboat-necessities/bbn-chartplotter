#pragma once
#include "scheduler/parallel.hpp"
#include "scheduler/worker_pool.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <stop_token>
#include <thread>
#include <vector>

namespace chart_api::chart::routing {
// Eight-neighbour distance to the nearest closed cell, capped at limit.
// Each strip reads an overlap of limit rows on either side, so a closed cell
// beyond the overlap cannot affect its output. Only the middle rows are
// published. The input stays immutable until every worker has joined.
inline std::vector<std::uint8_t> clearanceGrid(int width, int height, std::uint8_t limit, const auto &open,
                                               std::stop_token stop) {
    const auto count = size_t(width) * height;
    if (!count || stop.stop_requested())
        return {};
    std::vector<std::uint8_t> result(count);
    // Amortize thread startup and keep each working strip small on the Pi.
    const int rows = std::max(64, 131072 / width);
    const unsigned workers = std::min<unsigned>(::chart::defaultWorkerCount(), (height + rows - 1) / rows);
    std::atomic<int> next{};
    ::chart::runWorkers(workers, [&] {
        std::vector<std::uint8_t> strip;
        const auto stride = size_t(width) + 2;
        while (!stop.stop_requested()) {
            const int first = next.fetch_add(rows, std::memory_order_relaxed);
            if (first >= height)
                break;
            const int last = std::min(height, first + rows);
            const int begin = std::max(0, first - limit), end = std::min(height, last + limit);
            // Sentinel columns and rows leave the outside of the map neutral.
            strip.assign(stride * (end - begin + 2), limit);
            for (int y = begin; y < end; ++y) {
                if (stop.stop_requested())
                    return;
                auto *row = strip.data() + (y - begin + 1) * stride + 1;
                const auto *above = row - stride;
                for (int x = 0; x < width; ++x) {
                    if (!open(size_t(y) * width + x))
                        row[x] = 0;
                    else
                        row[x] = std::min<int>(limit, 1 + std::min({row[x - 1], above[x - 1], above[x], above[x + 1]}));
                }
            }
            for (int y = end; y-- > first;) {
                if (stop.stop_requested())
                    return;
                auto *row = strip.data() + (y - begin + 1) * stride + 1;
                const auto *below = row + stride;
                for (int x = width; x--;)
                    row[x] = std::min<int>(row[x], 1 + std::min({row[x + 1], below[x - 1], below[x], below[x + 1]}));
                if (y < last)
                    std::copy_n(row, width, result.data() + size_t(y) * width);
            }
            std::this_thread::yield();
        }
    });
    if (stop.stop_requested())
        return {};
    return result;
}
} // namespace chart_api::chart::routing
