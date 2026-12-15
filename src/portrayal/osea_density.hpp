/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "portrayal/chart_projection.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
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
    using XY = Projection::Position;
    struct Label { XY anchor; float scale; };
    std::unordered_map<std::string, std::vector<Label>> names_;
public:
    float limit(std::string_view name, XY anchor, float scale) {
        if (name.empty() || scale <= 0) return scale;
        auto& labels = names_[std::string(name)];
        for (const auto& other : labels) {
            if (other.scale < scale) continue;
            const auto distance = std::hypot(other.anchor.x - anchor.x, other.anchor.y - anchor.y);
            scale = std::min(scale, std::max(1.F, static_cast<float>(std::floor(distance / 0.06))));
        }
        if (scale > 1) labels.push_back({anchor, scale});
        return scale;
    }
};

} // namespace chart
