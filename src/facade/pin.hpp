#pragma once
#include "charts/dataset_generation.hpp"
namespace chart { class FeatureStore; }
namespace chart_api::chart::detail {
struct Pin {
    std::shared_ptr<const ::chart::DatasetGeneration> generation;
    std::shared_ptr<::chart::FeatureStore> evidence{};
};
} // namespace chart_api::chart::detail
