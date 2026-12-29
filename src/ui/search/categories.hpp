/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/queries.hpp>

#include <span>
#include <string>
#include <string_view>

// What people look for on the water, and the chart classes that it stands for.
namespace chart::app::search {

enum class Tint { sky, amber, coral, violet, accent };

struct Category {
    std::string_view title;
    std::string_view icon;
    Tint tint{};
    std::vector<chart_api::chart::ObjectKind> kinds;
};

[[nodiscard]] std::span<const Category> categories();

// How a found object is presented.
struct Look {
    std::string type; // In the language of the user, where it has a word for it.
    std::string_view icon;
    Tint tint{};
};
[[nodiscard]] Look look(const chart_api::chart::FoundObject& object);

// The facts that matter for a class: the light, the clearance, the depth or
// what a harbour offers. Empty if the chart does not say.
[[nodiscard]] std::string facts(const chart_api::chart::FoundObject& object, bool feet);

} // namespace chart::app::search
