/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

namespace chart {

// Includes the raw extract, its provenance and any geometry companions.
std::vector<std::filesystem::path> openSeaMapInputs(const std::filesystem::path& raw);

ChartRecordSource readOpenSeaMapRecords(const std::filesystem::path& raw, std::string_view cell,
                                        const std::filesystem::path& workspace, std::size_t workingBytes,
                                        std::uintmax_t temporaryDiskBytes, std::stop_token stop);

} // namespace chart
