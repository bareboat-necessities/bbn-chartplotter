/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <memory>

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

namespace chart {

using GdalChart = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using PortrayalRecord = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;

GdalChart openChartDataset(const std::filesystem::path& path, EncStandard standard);
DatasetMetadata readChartMetadata(GDALDataset& dataset, const std::filesystem::path& path, EncStandard standard);
ChartDataset readChartDataset(GDALDataset& input, const std::filesystem::path& path, EncStandard standard,
                              std::stop_token stop);

// The S-52 geometry fallbacks use the legacy OGR field names. Construct a
// disposable view from a chart object for those call sites.
std::string_view portrayalAcronym(const ChartFeature& feature, EncStandard standard,
                                  bool inland24 = false);
PortrayalRecord makePortrayalRecord(const ChartFeature& feature, EncStandard standard, GDALDataset* input = nullptr);
inline PortrayalRecord makePortrayalRecord(const ChartFeature& feature, EncStandard standard, GDALDataset& input) {
    return makePortrayalRecord(feature, standard, &input);
}

} // namespace chart
