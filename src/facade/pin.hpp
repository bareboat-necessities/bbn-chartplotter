#pragma once
#include "charts/dataset_generation.hpp"
namespace chart { class FeatureStore; }
namespace chart_api::chart::detail {
struct ObjectPack;
struct Pin {
    std::shared_ptr<const ::chart::DatasetGeneration> generation;
    std::shared_ptr<::chart::FeatureStore> evidence{};
    std::shared_ptr<const ObjectPack> pack{};
};
} // namespace chart_api::chart::detail
