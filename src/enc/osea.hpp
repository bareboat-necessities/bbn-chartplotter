/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "enc/feature_model.hpp"

namespace chart {

inline constexpr unsigned oseaPortrayalScale = 22000;

// A single OSM way can supply the footprint of a structure and the
// equipment mounted on it. The catalogue portrays these at a point.
inline constexpr bool oseaPointEquipment(std::string_view type) {
    return type == "LightAllAround" || type == "LightSectored" || type == "FogSignal" ||
           type == "RadarReflector" || type == "RadarTransponderBeacon" || type == "Daymark" ||
           type == "PhysicalAISAidToNavigation";
}

DatasetMetadata readOseaRecords(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop);
ChartRecordSource spoolOseaDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                  std::stop_token stop);

} // namespace chart
