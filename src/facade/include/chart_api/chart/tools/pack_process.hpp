#pragma once
#include <chart_api/chart/storage.hpp>
#include <functional>
#include <ostream>
#include <stop_token>

namespace chart::app::setup {
using PackProcess = std::function<chart_api::chart::Result<chart_api::chart::PackReport>(
    const chart_api::chart::PackRequest&, std::stop_token, std::ostream&)>;
} // namespace chart::app::setup
