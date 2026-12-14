/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace chart {

[[nodiscard]] std::size_t residentBytes(const Chart& chart);
// True when all geometry in the chart's intersection with the requested
// viewport is resident. Compare every visible copy in wrapped world space.
[[nodiscard]] bool chartMeshCovers(Bounds chartBounds, const std::optional<ChartMeshPage>& page, Bounds viewport);

// Which decoded charts stay in memory. Pinned inputs stay resident. Remaining
// space goes to the current view in selection order, predicted pan/zoom cells,
// previous view and recently shown cells, in that order.
class ResidentChartCache {
public:
    explicit ResidentChartCache(std::size_t budgetBytes) : budget_(budgetBytes) {}

    void pin(const std::string& cell);
    void add(const std::string& cell, std::size_t bytes);
    // Drop a superseded viewport page before a pressure retry.
    bool retire(const std::string& cell);
    [[nodiscard]] bool contains(const std::string& cell) const { return entries_.contains(cell); }
    void show(const std::vector<std::string>& cells, std::span<const std::string> predicted = {});
    // Replacing the same view's selection preserves its fallback candidates.
    void reselect(const std::vector<std::string>& cells, std::span<const std::string> predicted = {});
    // Keep at most the budget, or the size of the pinned inputs if larger.
    [[nodiscard]] std::vector<std::string> evict();
    // Explicit pressure eviction releases speculative and past viewport residency.
    [[nodiscard]] std::vector<std::string> evictOffscreen(const std::unordered_set<std::string>& displayed = {});
    [[nodiscard]] std::size_t budget() const { return budget_; }
    [[nodiscard]] std::size_t bytes() const { return total_; }
    [[nodiscard]] std::size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::size_t bytes{};
        std::uint64_t shown{};
    };

    std::size_t budget_;
    std::size_t total_{};
    std::uint64_t sequence_{};
    std::unordered_map<std::string, Entry> entries_;
    std::unordered_set<std::string> pinned_;
    std::unordered_map<std::string, std::size_t> current_, previous_, predicted_;
};

} // namespace chart
