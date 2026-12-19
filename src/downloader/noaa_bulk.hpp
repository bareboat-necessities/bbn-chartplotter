/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "cache/freshness.hpp"
#include "downloader/enc_archive.hpp"

namespace chart {

using NoaaProgress = std::function<void(std::size_t, std::size_t, std::string)>;

void cacheNoaaCollection(const std::filesystem::path& directory, const std::vector<std::string>& cells,
                         RefreshPolicy policy, bool refresh, const NoaaProgress& progress,
                         std::stop_token stop, const ResourceManager* resources);

} // namespace chart
