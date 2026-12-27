#pragma once
#include <bbn/chart/storage.hpp>
namespace bbn::chart::detail {
struct StorageJob {
    bool download{}, preparation{}, preview{}, resumable{};
    std::optional<PackAction> action;
    std::shared_ptr<PackReport> report;
};
} // namespace bbn::chart::detail
