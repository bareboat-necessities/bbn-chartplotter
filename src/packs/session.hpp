#pragma once
#include "manager.hpp"
#include "../facade/include/chart_api/chart/packs.hpp"

namespace chart_api::packs {
struct Session {
    std::filesystem::path directory;
    Acquire acquireRaster{};
    EnsurePortrayal ensurePortrayal;
    bool activate{};
    unsigned transferLimit{4};
};
::chart_api::chart::PackReport manage(const Session&, const ::chart_api::chart::PackRequest&, bool offline,
                               std::stop_token, const std::function<void(double)>& progress, std::ostream* log=nullptr);
}
