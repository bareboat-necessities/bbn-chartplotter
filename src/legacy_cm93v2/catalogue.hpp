/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"
#include "legacy_cm93v2/conversion.hpp"

#include <map>

namespace chart::cm93 {

// Imported cells by name.
using Catalogue = std::map<std::string, ProviderCell, std::less<>>;

[[nodiscard]] ProviderCell catalogueCell(std::string cell, CellDescription description, std::string version,
                                         std::uint64_t packageBytes);
// An absent file is an empty catalogue.
[[nodiscard]] Catalogue openCatalogue(const std::filesystem::path& path, std::stop_token stop);
void writeCatalogue(const std::filesystem::path& path, const Catalogue& catalogue);

} // namespace chart::cm93
