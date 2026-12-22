// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include <filesystem>
#include <iosfwd>
#include <stop_token>
#include <string>

namespace bbn::packs {
void raster(const std::string& id, const std::filesystem::path& cache,
            std::ostream& out, std::stop_token stop);
}
