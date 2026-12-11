/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <limits>

class OGRGeometry;

namespace chart {

inline constexpr std::string_view openSeaMapFilterVersion = "nautical-4";

// Extracts may have an upstream replication timestamp in their PBF header.
[[nodiscard]] std::optional<std::string> openSeaMapSnapshotTimestamp(const std::filesystem::path& input);

// Decode local OSM XML/PBF, retaining only normalized nautical records.
// The caller owns the cache generation and reserves the working memory and disk.
void decodeOpenSeaMap(const std::filesystem::path& input, const std::filesystem::path& workspace,
                      std::size_t workingBytes, std::stop_token stop, const ChartRecordConsumer& consume,
                      std::uintmax_t temporaryDiskBytes = std::numeric_limits<std::uintmax_t>::max(),
                      const ChartRecordReplay& supplementalWater = {});

// Read preassembled land or marine-water polygons and emit only the supplied WGS84 footprint.
void decodeOpenSeaMapSurface(const std::filesystem::path& input, const OGRGeometry& footprint,
                             bool water, std::size_t workingBytes, std::stop_token stop,
                             const ChartRecordConsumer& consume);

} // namespace chart
