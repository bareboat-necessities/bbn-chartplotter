#pragma once
#include "manager.hpp"
#include "../facade/include/bbn/chart/packs.hpp"

namespace bbn::packs {
struct Session {
    std::filesystem::path directory;
    Acquire acquireRaster{};
    EnsurePortrayal ensurePortrayal;
    bool activate{};
    unsigned transferLimit{4};
};
::bbn::chart::PackReport manage(const Session&, const ::bbn::chart::PackRequest&, bool offline,
                               std::stop_token, const std::function<void(double)>& progress, std::ostream* log=nullptr);
}
