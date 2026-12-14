/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/cache_paths.hpp"

#include <cstdlib>
#include <stdexcept>

namespace chart {

namespace fs = std::filesystem;

fs::path defaultCacheDirectory() {
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && fs::path(xdg).is_absolute()) {
        return fs::path(xdg) / "chartplotter";
    }
    const char* home = std::getenv("HOME");
    if (home && *home) {
        return fs::path(home) / ".cache" / "chartplotter";
    }
    throw std::runtime_error("Set HOME or provide --cache-dir");
}

} // namespace chart
