/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/portrayal_settings.hpp"

#include <string_view>

namespace chart {

struct FeatureDates {
    std::string_view fixed_start;
    std::string_view fixed_end;
    std::string_view seasonal_start;
    std::string_view seasonal_end;
};

struct DatePortrayal {
    bool visible{true};
    bool highlight{};
};

std::optional<std::chrono::sys_days> parse_portrayal_date(std::string_view date);
DatePortrayal date_portrayal(const FeatureDates& dates, const std::optional<PortrayalDateRange>& selection);

} // namespace chart
