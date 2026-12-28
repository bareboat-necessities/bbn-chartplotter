#pragma once
#include <chart_api/chart/storage.hpp>
namespace chart_api::chart::detail {
struct StorageJob {
    bool download{}, preparation{}, preview{}, resumable{};
    std::optional<PackAction> action;
    std::shared_ptr<PackReport> report;
};
} // namespace chart_api::chart::detail
