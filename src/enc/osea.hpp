/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "enc/feature_model.hpp"

namespace chart {

bool isOseaDataset(const DatasetMetadata& metadata);
// OSEA also uses S-101 names, but only a real S-101 chart follows its rules on text and language.
bool isNativeS101(const DatasetMetadata& metadata);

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
// Inspect only depth frame headers; no decompression or geometry allocation.
std::size_t oseaDepthReservation(const std::filesystem::path& depth, std::stop_token stop);
std::size_t oseaPreparationReservation(const std::filesystem::path& tile, std::size_t estimate,
                                       std::stop_token stop);
// Queue admission precedes extraction. Charge the largest possible single
// frame until the decoder can inspect the actual companion headers.
inline constexpr std::size_t hydroFrameBudget(std::size_t compressed, std::size_t decoded) {
    return wholeCellDecoderOverhead + compressed + 7 * decoded;
}
inline std::size_t oseaSliceReservation(std::uint32_t length, std::uint64_t depthBytes = 0) {
    if (depthBytes) return hydroFrameBudget(depthBytes < (34u << 20) ? depthBytes : (34u << 20), 32u << 20);
    return oseaDecoderReservation(wholeCellDecoderOverhead + 6ULL * length);
}

// Approach and Harbor share a physical grid. Limit overzoom to one
// physical step, so General models never appear on harbor charts.
constexpr unsigned oseaContextBand(unsigned band) {
    return band == 4 || band == 5 ? 3 : band == 3 ? 2 : 0;
}

struct OseaWindow {
    FeatureBounds bounds;
    unsigned scale{};
};
DatasetMetadata readOseaRecords(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop, std::optional<OseaWindow> window = {},
                                const std::string& depthTile = {});
ChartRecordSource spoolOseaDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                  std::stop_token stop, std::optional<OseaWindow> window = {},
                                  std::size_t* largestGeometry = nullptr, std::size_t recordBufferBytes = 0,
                                  const std::string& depthTile = {});

} // namespace chart
