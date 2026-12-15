/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "portrayal/chart_projection.hpp"
#include "portrayal/scene.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace chart {

// Dense drainage grids can put both banks of many ditches into one pixel.
// Measure local stroke length in projected metres. The fills remain exact.
class OseaBankDensity {
    using XY = Projection::Position;
    static constexpr double side = 1000;
    std::unordered_map<std::uint64_t, double> lengths_;

    static std::uint64_t key(XY a, XY b) {
        const auto cell = [](double u, double v) {
            return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor((u + v) / (2 * side))));
        };
        return (std::uint64_t{cell(a.x, b.x)} << 32) | cell(a.y, b.y);
    }
public:
    void add(XY a, XY b) {
        lengths_[key(a, b)] += std::min(side, std::hypot(b.x - a.x, b.y - a.y));
    }
    float limit(XY a, XY b) const {
        const auto it = lengths_.find(key(a, b));
        if (it == lengths_.end() || it->second < 8 * side) return 0;
        // Estimate spacing as area / length. Aim for at least 1.2 mm
        // between lines, and show every bank throughout Berthing.
        return std::max(15000.F, static_cast<float>(side * side / (0.0012 * it->second)));
    }
};

// A single canal can be split across dozens of named OSM ways. Let the
// same name repeat as its anchors separate on screen, about 60 mm apart.
class OseaWaterwayNames {
    struct Label { EncPoint point; float scale; };
    std::vector<Label> labels_;
    std::unordered_map<std::string, std::vector<std::size_t>> names_;
public:
    void add(std::string_view name, EncPoint point, float scale) {
        names_[std::string(name)].push_back(labels_.size());
        labels_.push_back({std::move(point), scale});
    }

    // A later fragment may become visible at a wider scale. Give it first
    // choice, then replay just these labels in their original source order.
    template<class Emit>
    void finish(Emit emit) && {
        for (auto& [name, group] : names_) {
            if (group.size() < 2) continue;
            std::sort(group.begin(), group.end(), [&](auto i, auto j) {
                const auto& a = labels_[i];
                const auto& b = labels_[j];
                if (a.scale != b.scale) return a.scale > b.scale;
                if (a.point.x != b.point.x) return a.point.x < b.point.x;
                if (a.point.y != b.point.y) return a.point.y < b.point.y;
                return i < j;
            });
            for (auto it = group.begin(); it != group.end(); ++it) {
                auto& label = labels_[*it];
                for (auto prev = group.begin(); prev != it && label.scale > 1; ++prev) {
                    const auto& other = labels_[*prev];
                    const auto distance = std::hypot(other.point.x - label.point.x, other.point.y - label.point.y);
                    const auto spacing = std::max(1.F, static_cast<float>(std::floor(distance / 0.06)));
                    if (spacing < other.scale) label.scale = std::min(label.scale, spacing);
                }
            }
        }
        for (auto& label : labels_) emit(std::move(label.point), label.scale);
    }
};

} // namespace chart
