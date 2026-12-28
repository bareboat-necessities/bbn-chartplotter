#pragma once
#include <bbn/chart/storage.hpp>
#include <functional>
#include <ostream>
#include <stop_token>

namespace chart::app::setup {
using PackProcess = std::function<bbn::chart::Result<bbn::chart::PackReport>(
    const bbn::chart::PackRequest&, std::stop_token, std::ostream&)>;
} // namespace chart::app::setup
