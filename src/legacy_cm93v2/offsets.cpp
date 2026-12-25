/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/offsets.hpp"

#include "legacy_cm93v2/attributes.hpp"

#include <algorithm>
#include <cmath>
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

// Positions on the boundary count as inside.
bool contains(const std::vector<GridPoint>& boundary, GridPoint position) {
    const std::int64_t x = position.x, y = position.y;
    bool inside{};
    for (std::size_t i = 0, previous = boundary.size() - 1; i < boundary.size(); previous = i++) {
        const auto a = boundary[previous], b = boundary[i];
        const bool above = a.y > y;
        const auto side = (std::int64_t{b.x} - a.x) * (y - a.y) - (std::int64_t{b.y} - a.y) * (x - a.x);
        if (side == 0 && x >= std::min(a.x, b.x) && x <= std::max(a.x, b.x) && y >= std::min(a.y, b.y) && y <= std::max(a.y, b.y)) {
            return true;
        }
        if (above != (b.y > y) && (side > 0) == above) inside = !inside;
    }
    return inside;
}

} // namespace

Offsets::Offsets(const Cell& cell, const Dictionary& dictionary) {
    for (const auto& object : cell.objects) {
        if (object.shape != Shape::area || dictionary.classes[object.classNumber] != coverageClass) continue;
        auto rings = cell.rings(object);
        if (rings.empty()) continue;
        Area area{{}, std::move(rings.front())};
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

} // namespace chart::cm93
