/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"

namespace chart {

namespace point_detail {

std::uint64_t position_key(float x, float y) {
    return (static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(x)) << 32U) | std::bit_cast<std::uint32_t>(y);
}

std::uint64_t position_key(const EncPoint& point) { return position_key(point.x, point.y); }

void LightLocation::add(const EncPoint& light) {
    const auto* rule = feature_code(light);
    if (std::string_view(rule) == "LightSectored") {
        return;
    }
    if (first_light) {
        second_rule = rule;
    } else {
        first_light = &light;
        first_rule = rule;
    }
}

SectorKey sector_key(const EncPoint& point) {
    return {get(point, "PORTRAYAL_SECTOR_GROUP"), get(point, "SCAMIN")};
}

SectorGroups sector_groups(std::span<const EncPoint> points) {
    SectorGroups groups;
    for (const auto& point : points) {
        if (point.acronym != "LIGHTS") continue;
        const auto group = sector_key(point);
        if (group.first.empty() || std::string_view(feature_code(point)) != "LightSectored") continue;
        const auto visibility = integer_list(get(point, "LITVIS"));
        // Obscured light sectors retain their own display. S-65 §12.8.6.1
        // specifies that they are omitted from the combined S-101 feature.
        if (std::ranges::find(visibility, 7) == visibility.end()) {
            groups[group].push_back(&point);
        }
    }
    std::erase_if(groups, [](const auto& item) {
        const auto& members = item.second;
        if (members.size() < 2) return true;
        // Keep feature-level properties on the source feature when a combined
        // portrayal could change their meaning or when display lifetimes differ.
        constexpr std::array attributes{"CATLIT", "HEIGHT", "VERDAT", "STATUS", "OBJNAM", "NOBJNM", "EXCLIT", "MLTYLT",
            "SCAMIN", "SCAMAX", "DATSTA", "DATEND", "PERSTA", "PEREND", "MARSYS"};
        const auto& first = *members.front();
        return std::ranges::any_of(members, [&](const EncPoint* member) {
            return position_key(*member) != position_key(first) ||
                !std::ranges::all_of(attributes, [&](const char* key) { return get(*member, key) == get(first, key); });
        });
    });
    return groups;
}

bool buoy_or_beacon(const EncPoint& point) {
    return point.acronym.starts_with("BOY") || point.acronym.starts_with("BCN") ||
           point.acronym == "LITFLT" ||
           (point.acronym == "MORFAC" && get(point, "CATMOR") == "7");
}

TopmarkAssociations::TopmarkAssociations(const std::vector<EncPoint>& points) {
    std::unordered_map<std::string_view, const EncPoint*> ids;
    for (const auto& point : points) {
        if (const auto id = get(point, "LNAM"); !id.empty()) {
            ids.try_emplace(id, &point);
        }
    }
    for (const auto& point : points) {
        feature_references(point, [&](std::string_view id) {
            const auto linked = ids.find(id);
            if (linked == ids.end()) {
                return;
            }
            const auto* other = linked->second;
            if (point.acronym == "TOPMAR" && buoy_or_beacon(*other)) {
                link(*other, point);
            } else if (other->acronym == "TOPMAR" && buoy_or_beacon(point)) {
                link(point, *other);
            }
        });
    }
    const auto addUnique = [](auto& positions, const EncPoint& point) {
        auto [position, inserted] = positions.try_emplace(position_key(point), &point);
        if (!inserted) position->second = nullptr;
    };
    std::unordered_map<std::uint64_t, const EncPoint*> marks, availableSupports;
    for (const auto& point : points) {
        if (point.acronym == "TOPMAR" && !attached_.contains(&point)) addUnique(marks, point);
        if (buoy_or_beacon(point) && !supports_.contains(&point)) addUnique(availableSupports, point);
    }
    for (const auto& [anchor, mark] : marks) {
        const auto support = availableSupports.find(anchor);
        if (mark && support != availableSupports.end() && support->second) link(*support->second, *mark);
    }
}

void TopmarkAssociations::link(const EncPoint& support, const EncPoint& mark) {
    const auto inserted = supports_.try_emplace(&support, &mark);
    if (inserted.first->second == &mark) {
        attached_.insert(&mark);
    }
}

} // namespace point_detail

} // namespace chart
