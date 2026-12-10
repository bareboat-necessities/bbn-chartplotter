/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>

namespace chart {

using RefreshTime = std::chrono::sys_seconds;

struct RefreshPolicy {
    // Zero disables automatic age-based checks. A manual request checks each
    // encountered object at most once after this timestamp.
    std::chrono::seconds maxAge{};
    std::chrono::seconds retryAfter{std::chrono::minutes(5)};
    RefreshTime manualSince{};
};

struct RefreshStatus {
    RefreshTime lastAttempt{};
    RefreshTime lastSuccess{};
    std::string failure;

    [[nodiscard]] bool due(RefreshPolicy policy, RefreshTime now) const {
        if (!failure.empty() && now - lastAttempt < policy.retryAfter) return false;
        return (policy.manualSince != RefreshTime{} && lastSuccess < policy.manualSince) ||
               (policy.maxAge.count() > 0 && now - lastSuccess >= policy.maxAge);
    }
};

// Status is attached to a canonical cached NOAA source or catalogue path and
// atomically replaced without modifying the downloaded data or validators.
[[nodiscard]] RefreshStatus readRefreshStatus(const std::filesystem::path& source);
void writeRefreshStatus(const std::filesystem::path& source, const RefreshStatus& status);

inline RefreshTime refreshNow() {
    return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
}

void noteRefresh(const std::filesystem::path& source, std::string failure = {});

template <class Select>
auto withNoaaCatalogueRefresh(const std::filesystem::path& cache, RefreshPolicy policy, bool offline,
                              std::stop_token stop, Select select,
                              const std::function<void(std::string)>& warn = {}) {
    const auto index = cache / "noaa" / "catalog-v1.txt";
    if (offline) return select(false);
    std::error_code ignored;
    const bool installed = std::filesystem::is_regular_file(index, ignored);
    const bool refresh = readRefreshStatus(index).due(policy, refreshNow());
    if (!refresh && installed) return select(false);
    try {
        auto result = select(refresh);
        if (!stop.stop_requested()) noteRefresh(index);
        return result;
    } catch (const std::exception& error) {
        if (stop.stop_requested()) throw;
        noteRefresh(index, error.what());
        if (!installed) throw;
        if (warn) warn(error.what());
        return select(false);
    }
}

} // namespace chart
