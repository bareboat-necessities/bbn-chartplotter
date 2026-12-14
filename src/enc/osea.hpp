/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "enc/feature_model.hpp"

namespace chart {

inline constexpr unsigned oseaPortrayalScale = 22000;
DatasetMetadata readOseaRecords(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop);
ChartRecordSource spoolOseaDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                  std::stop_token stop);

} // namespace chart
