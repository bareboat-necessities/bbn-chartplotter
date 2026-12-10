/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/chart_plan.hpp"
#include "enc/native_portrayal_options.hpp"

#include <chrono>
#include <functional>
#include <map>

namespace chart {

enum class SafetyPreparationState { active, pending, failed };

struct SafetyPreparationStatus {
    SafetyConfiguration requested;
    SafetyConfiguration effective;
    SafetyPreparationState state{SafetyPreparationState::active};
    std::size_t prepared{};
    std::size_t required{};
    std::map<std::string, std::string, std::less<>> unavailable;
    std::string error;
    std::chrono::milliseconds elapsed{};
};

// A finite transaction for one selected chart set. No candidate chart is
// drawable until the entire result has been validated and handed to the UI.
class SafetyPreparation {
public:
    SafetyPreparation(SafetyConfiguration requested, SafetyConfiguration effective, std::size_t budget);

    void require(const DesiredCharts& desired);
    void fail(std::string_view cell, std::string_view reason);
    void accept(Chart chart);
    void finish(const std::function<bool(const Chart&)>& stillCurrent, std::string error = {});
    [[nodiscard]] const SafetyPreparationStatus& status() const { return status_; }
    [[nodiscard]] std::vector<Chart> release();

private:
    std::map<std::string, std::optional<Chart>, std::less<>> charts_;
    std::optional<Bounds> viewport_;
    std::size_t budget_;
    std::size_t bytes_{};
    SafetyPreparationStatus status_;
    std::chrono::steady_clock::time_point started_{std::chrono::steady_clock::now()};
};

} // namespace chart
