/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/dataset_generation.hpp"
#include "relief/enc_relief.hpp"

namespace chart {

struct NormalizedReliefPartition {
    EncReliefObservations observations;
    EncReliefDatums datums;
    bool hasDepth{};
};

// A complete traversal may produce an empty partition. Missing or canceled
// source reads return nullopt so the caller can retry them later.
std::optional<NormalizedReliefPartition> readNormalizedReliefPartition(const DatasetGeneration& generation,
    std::string_view cell, Bounds partition, const std::filesystem::path& raster, std::stop_token stop,
    const std::shared_ptr<ResourceManager>& resources);

} // namespace chart
