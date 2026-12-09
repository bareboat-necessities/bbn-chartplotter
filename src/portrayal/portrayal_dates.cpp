/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/portrayal_dates.hpp"

#include <algorithm>
#include <charconv>

namespace chart {
namespace {

using namespace std::chrono;

unsigned digits(std::string_view value) {
    unsigned result{};
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end ? result : 0;
}

std::optional<sys_days> fixed_bound(std::string_view value, bool end) {
    if (value.size() != 4 && value.size() != 6 && value.size() != 8) {
        return std::nullopt;
    }
    const auto yyyy = digits(value.substr(0, 4));
    const auto mm = value.size() >= 6 ? digits(value.substr(4, 2)) : (end ? 12U : 1U);
    if (yyyy == 0 || mm == 0 || mm > 12) {
        return std::nullopt;
    }
    const auto month_value = year(static_cast<int>(yyyy)) / month(mm);
    const auto dd = value.size() == 8 ? digits(value.substr(6, 2)) :
        (end ? static_cast<unsigned>((month_value / last).day()) : 1U);
    const auto date = month_value / day(dd);
    return date.ok() ? std::optional(sys_days(date)) : std::nullopt;
}

struct SeasonBound {
    unsigned month{};
    unsigned day{};
    bool end{};

    std::optional<sys_days> in(year yyyy) const {
        const auto month_value = yyyy / std::chrono::month(month);
        const auto date = month_value / (day != 0 ? std::chrono::day(day) :
            (end ? (month_value / last).day() : std::chrono::day(1)));
        return date.ok() ? std::optional(sys_days(date)) : std::nullopt;
    }
};

std::optional<SeasonBound> seasonal_bound(std::string_view value, bool end) {
    if (!value.starts_with("--") || (value.size() != 4 && value.size() != 6)) {
        return std::nullopt;
    }
    const auto mm = digits(value.substr(2, 2));
    const auto dd = value.size() == 6 ? digits(value.substr(4, 2)) : 0U;
    if (mm == 0 || mm > 12 || (value.size() == 6 && dd == 0)) {
        return std::nullopt;
    }
    const SeasonBound bound{mm, dd, end};
    return bound.in(year(2000)) ? std::optional(bound) : std::nullopt;
}

bool includes(const PortrayalDateRange& range, std::optional<sys_days> date) {
    return date && range.first <= *date && *date <= range.last;
}

} // namespace

std::optional<std::chrono::sys_days> parse_portrayal_date(std::string_view date) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') {
        return std::nullopt;
    }
    const char compact[]{date[0], date[1], date[2], date[3], date[5], date[6], date[8], date[9]};
    return fixed_bound(std::string_view(compact, sizeof(compact)), false);
}

DatePortrayal date_portrayal(const FeatureDates& dates, const std::optional<PortrayalDateRange>& selection) {
    if (dates.fixed_start.empty() && dates.fixed_end.empty() &&
        dates.seasonal_start.empty() && dates.seasonal_end.empty()) {
        return {};
    }
    const auto fixed_start = fixed_bound(dates.fixed_start, false);
    const auto fixed_end = fixed_bound(dates.fixed_end, true);
    const auto seasonal_start = seasonal_bound(dates.seasonal_start, false);
    const auto seasonal_end = seasonal_bound(dates.seasonal_end, true);
    if (!selection) {
        return {.visible = true, .highlight = fixed_start.has_value() || fixed_end.has_value() ||
            seasonal_start.has_value() || seasonal_end.has_value()};
    }

    const PortrayalDateRange active{std::max(selection->first, fixed_start.value_or(selection->first)),
                                    std::min(selection->last, fixed_end.value_or(selection->last))};
    if (active.first > active.last) {
        return {.visible = false};
    }
    const bool fixed_highlight = includes(*selection, fixed_start) || includes(*selection, fixed_end);
    if (!seasonal_start || !seasonal_end) {
        return {.visible = true, .highlight = fixed_highlight};
    }

    // A season starting in one year may remain active in the next year.
    const bool crosses_year = seasonal_start->in(year(2000)) > seasonal_end->in(year(2000));
    const auto first_year = year_month_day(active.first).year();
    const auto last_year = year_month_day(active.last).year();
    DatePortrayal result{.visible = false, .highlight = fixed_highlight};
    for (auto yyyy = first_year - years(crosses_year); yyyy <= last_year; yyyy += years(1)) {
        const auto first = seasonal_start->in(yyyy);
        const auto last = seasonal_end->in(yyyy + years(crosses_year));
        if (first && last && *first <= active.last && *last >= active.first) {
            result.visible = true;
            result.highlight = result.highlight || includes(active, first) || includes(active, last);
            if (result.highlight) {
                break;
            }
        }
    }
    return result;
}

} // namespace chart
