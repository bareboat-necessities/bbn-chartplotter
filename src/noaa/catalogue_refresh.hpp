/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "cache/cache_paths.hpp"
#include "cache/freshness.hpp"

#include <functional>
#include <stop_token>

namespace chart {

template <class Select>
auto withNoaaCatalogueRefresh(const std::filesystem::path& cache, RefreshPolicy policy, bool offline,
                              std::stop_token stop, Select select,
                              const std::function<void(std::string)>& warn = {}) {
    const auto index = cache_paths::noaaCatalogue(cache);
    if (offline) return select(false);
    std::error_code ignored;
    const bool installed = std::filesystem::is_regular_file(index, ignored);
    const bool refresh = readRefreshStatus(index).due(policy, refreshNow());
    if (!refresh && installed) return select(false);
    try {
        auto result = select(refresh);
        if (!stop.stop_requested()) noteRefresh(index);
        return result;
    } catch (const std::exception& error) {
        if (stop.stop_requested()) throw;
        noteRefresh(index, error.what());
        if (!installed) throw;
        if (warn) warn(error.what());
        return select(false);
    }
}

} // namespace chart
