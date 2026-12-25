/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/offsets.hpp"

#include "legacy_cm93v2/attributes.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <variant>

namespace chart::cm93 {
namespace {

// Chart datums lie within a few kilometres of WGS 84. Anything beyond is damage.
constexpr double plausible = 10'000;
constexpr double significant = 1;

double metres(const AttributeValue& value) {
    const auto* real = std::get_if<double>(&value);
    return real && std::abs(*real) <= plausible ? *real : 0;
}

bool contains(const std::vector<GridPoint>& boundary, GridPoint position) {
    bool inside{};
    for (std::size_t i = 0, previous = boundary.size() - 1; i < boundary.size(); previous = i++) {
        const auto a = boundary[previous], b = boundary[i];
        if ((a.y > position.y) == (b.y > position.y)) continue;
        const double crossing = a.x + (double(b.x) - a.x) * (double(position.y) - a.y) / (double(b.y) - a.y);
        if (position.x < crossing) inside = !inside;
    }
    return inside;
}

} // namespace

Offsets::Offsets(const Cell& cell, const Dictionary& dictionary) {
    for (const auto& object : cell.objects) {
        if (object.shape != Shape::area || dictionary.classes[object.classNumber] != coverageClass) continue;
        auto rings = cell.rings(object);
        if (rings.empty()) continue;
        Area area{object.index, {}, std::move(rings.front())};
        readAttributes(object, dictionary, [&](std::uint8_t code, const AttributeValue& value) {
            const auto& name = dictionary.attributes[code].name;
            if (name == "_wgsox") area.offset.east = metres(value);
            else if (name == "_wgsoy") area.offset.north = metres(value);
        });
        areas_.push_back(std::move(area));
    }
    uniform_ = !areas_.empty() && std::ranges::all_of(areas_, [&](const Area& area) {
        return area.offset == areas_.front().offset;
    });
}

double Offsets::largest() const {
    double result{};
    for (const auto& area : areas_) result = std::max(result, std::hypot(area.offset.east, area.offset.north));
    return result > significant ? result : 0;
}

GridOffset Offsets::at(GridPoint position) const {
    // Also for the objects that reach beyond the only coverage.
    if (uniform_) return areas_.front().offset;
    const auto area = std::ranges::find_if(areas_, [&](const Area& item) { return contains(item.boundary, position); });
    return area == areas_.end() ? GridOffset{} : area->offset;
}

GridOffset Offsets::of(const CellObject& object, GridPoint centre) const {
    const auto area = std::ranges::find(areas_, object.index, &Area::object);
    return area == areas_.end() ? at(centre) : area->offset;
}

GridPoint centreOf(const std::vector<std::vector<GridPoint>>& rings) {
    GridPoint low{65535, 65535}, high;
    for (const auto& ring : rings) {
        for (const auto point : ring) {
            low = {std::min(low.x, point.x), std::min(low.y, point.y)};
            high = {std::max(high.x, point.x), std::max(high.y, point.y)};
        }
    }
    return {std::midpoint(low.x, high.x), std::midpoint(low.y, high.y)};
}

} // namespace chart::cm93
