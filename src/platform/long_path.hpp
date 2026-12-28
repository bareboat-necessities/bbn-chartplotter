// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include <filesystem>

namespace chart::platform {

// Pack members can exceed MAX_PATH even with a short installation root.
// longPathAware alone requires a machine-wide opt-in. Use the extended
// spelling only for filesystem access, never for portable inventory keys.
#ifdef _WIN32
std::filesystem::path extendedPath(std::filesystem::path path);
#else
inline std::filesystem::path extendedPath(std::filesystem::path path) { return path; }
#endif

} // namespace chart::platform
