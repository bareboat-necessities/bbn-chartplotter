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

// The S-57 object class that selects display rules without a catalogue entry.
std::string_view portrayalAcronym(const ChartFeature& feature, EncStandard standard,
                                  bool inland24 = false);

std::unique_ptr<OGRGeometry> featureGeometry(const ChartFeature& feature);

// For readers that build S-57 records without GDAL. The first two complete a
// feature or a spatial record from its source attributes.
void normalizeS57Record(ChartFeature& feature);
void linkS57Record(ChartFeature& record);
void setFeatureGeometry(ChartFeature& feature, const OGRGeometry& geometry);

// Rebuilds GDAL's S-57 row for the basic portrayal, which reads its fields directly.
PortrayalRecord makePortrayalRecord(const ChartFeature& feature);

} // namespace chart
