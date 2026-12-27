#pragma once
#include "charts/dataset_generation.hpp"
namespace chart { class FeatureStore; }
namespace bbn::chart::detail {
struct Pin {
    std::shared_ptr<const ::chart::DatasetGeneration> generation;
    std::shared_ptr<::chart::FeatureStore> evidence{};
};
} // namespace bbn::chart::detail
