#pragma once
#include "charts/dataset_generation.hpp"
namespace bbn::chart::detail {
struct Pin {
    std::shared_ptr<const ::chart::DatasetGeneration> generation;
};
} // namespace bbn::chart::detail
