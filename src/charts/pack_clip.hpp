#pragma once

#include "core/chart.hpp"
#include <span>
#include <stop_token>

namespace chart {
// Clip only decoded offline OSEA pages. Never change shared pack bytes.
void clipPackPage(Chart& page, std::span<const std::shared_ptr<const std::string>> regions,
                  std::stop_token stop);
}
