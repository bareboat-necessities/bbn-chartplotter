/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "enc/feature_model.hpp"

namespace chart {

// A single OSM way can supply the footprint of a structure and the
// equipment mounted on it. The catalogue portrays these at a point.
inline constexpr bool oseaPointEquipment(std::string_view type) {
    return type == "LightAllAround" || type == "LightSectored" || type == "FogSignal" ||
           type == "RadarReflector" || type == "RadarTransponderBeacon" || type == "Daymark" ||
           type == "PhysicalAISAidToNavigation" || type == "WindTurbine" ||
           type == "SpecialPurposeGeneralBeacon" || type == "SpecialPurposeGeneralBuoy";
}

// Reuse the S-57 code crosswalk for imported sounding attributes.
void normalizeOseaSoundingCodes(ChartFeature& feature);
std::size_t oseaDecoderReservation(std::size_t wholeCellEstimate);
inline constexpr std::size_t wholeCellDecoderOverhead = 4 * 1024 * 1024;
inline std::size_t oseaSliceReservation(std::uint32_t length) {
    return oseaDecoderReservation(wholeCellDecoderOverhead + 6ULL * length);
}

struct OseaWindow {
    FeatureBounds bounds;
    unsigned scale{};
};
DatasetMetadata readOseaRecords(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop, std::optional<OseaWindow> window = {});
ChartRecordSource spoolOseaDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                  std::stop_token stop, std::optional<OseaWindow> window = {},
                                  std::size_t* largestGeometry = nullptr, std::size_t recordBufferBytes = 0);

} // namespace chart
