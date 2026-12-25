/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#pragma once

#include "downloader/chart_provider.hpp"
#include "enc/feature_model.hpp"

#include <filesystem>
#include <iosfwd>
#include <stop_token>
#include <string_view>
#include <vector>

namespace chart {

// CM93 version 2 charts, from files that the user has. Importing copies each
// cell into the cache as a package of the "cm93" provider. From there on the
// cells are prepared, indexed and drawn like those of any other provider, but
// nothing is ever downloaded.

struct Cm93ImportSummary {
    std::size_t imported{}, retained{}, rejected{};
};

// Finds the cells and the dictionaries in a folder. Cells from earlier imports
// stay installed unless this folder has another version of them. Zero workers
// uses all available CPUs. Throws std::runtime_error if there is nothing to import.
Cm93ImportSummary importCm93Charts(const std::filesystem::path& folder, const std::filesystem::path& cache,
                                   std::ostream& report, unsigned workers = 0, std::stop_token stop = {});

// The list of imported cells.
std::vector<ProviderCell> readCm93Catalogue(const std::filesystem::path& path, std::stop_token stop);

// Part of the identity of a prepared chart, so that it follows the reader.
[[nodiscard]] std::string_view cm93ConversionVersion();

// Converts an imported package to the S-101 feature model.
DatasetMetadata readCm93Records(const std::filesystem::path& package, const ChartRecordConsumer& consume,
                                std::stop_token stop = {});
ChartRecordSource spoolCm93Dataset(const std::filesystem::path& package, const std::filesystem::path& workspace,
                                  std::stop_token stop = {}, std::size_t recordBufferBytes = 0);

} // namespace chart
