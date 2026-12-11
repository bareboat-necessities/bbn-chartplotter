/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/safety_preparation.hpp"

#include <functional>

namespace chart {

SafetyPreparation::SafetyPreparation(SafetyConfiguration requested, SafetyConfiguration effective, std::size_t budget)
    : budget_(budget), status_{std::move(requested), std::move(effective), SafetyPreparationState::pending,
                              0, 0, {}, {}, {}} {}

void SafetyPreparation::require(const DesiredCharts& desired) {
    viewport_ = desired.meshViewport;
    for (const auto& cell : desired.charts) charts_.try_emplace(cell);
    status_.required = charts_.size();
    for (const auto& cell : desired.unavailable) fail(cell, "Chart coverage unavailable");
    if (desired.truncated) status_.error = "Chart selection exceeded the viewport limit";
}

void SafetyPreparation::fail(std::string_view cell, std::string_view reason) {
    status_.unavailable.insert_or_assign(std::string(cell), reason);
}

void SafetyPreparation::accept(Chart chart) {
    const auto found = charts_.find(chart.id());
    if (found == charts_.end() || found->second || chart.portrayalRevision != status_.requested.revision) return;
    const auto& profile = status_.requested.portrayal;
    const auto& safety = chart.safetyPortrayal;
    const bool missingOfficialPortrayal = !isOpenSeaMapChart(chart.id()) &&
        (!safety || (profile.safety_depth && *profile.safety_depth != safety->depth) ||
                    (profile.safety_contour && *profile.safety_contour != safety->requestedContour));
    if (!chart.generation || missingOfficialPortrayal ||
        (viewport_ && !chartMeshCovers(chart.bounds, chart.meshPage, *viewport_))) {
        fail(chart.id(), "Incomplete safety portrayal artifact");
        return;
    }
    const auto bytes = residentBytes(chart);
    if (bytes > budget_ - bytes_) {
        fail(chart.id(), "Previous and requested safety portrayals exceed the decoded chart budget");
        return;
    }
    bytes_ += bytes;
    status_.unavailable.erase(found->first);
    found->second = std::move(chart);
    ++status_.prepared;
}

void SafetyPreparation::finish(const std::function<bool(const Chart&)>& stillCurrent, std::string error) {
    if (!error.empty()) status_.error = std::move(error);
    for (const auto& [cell, chart] : charts_) {
        if (!chart) status_.unavailable.try_emplace(cell, "Safety portrayal not prepared");
        else if (!stillCurrent(*chart)) fail(cell, "Dataset generation changed during safety preparation");
    }
    status_.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started_);
    if (status_.unavailable.empty() && status_.error.empty()) {
        status_.effective = status_.requested;
        status_.state = SafetyPreparationState::active;
    } else {
        status_.state = SafetyPreparationState::failed;
    }
}

std::vector<Chart> SafetyPreparation::release() {
    std::vector<Chart> result;
    if (status_.state == SafetyPreparationState::active) {
        result.reserve(charts_.size());
        for (auto& [id, chart] : charts_) result.push_back(std::move(*chart));
    }
    charts_.clear();
    return result;
}

} // namespace chart
