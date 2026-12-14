/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "freshness.hpp"
#include "cache_file.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <utility>

namespace chart {
namespace {

std::filesystem::path statusPath(const std::filesystem::path& source) {
    auto path = source;
    path += ".refresh";
    return path;
}

} // namespace

RefreshStatus readRefreshStatus(const std::filesystem::path& source) {
    std::ifstream in(statusPath(source));
    std::string version;
    std::int64_t attempt{}, success{};
    if (!(in >> version >> attempt >> success) || version != "BBN_REFRESH_1" || attempt < success || success < 0) {
        return {};
    }
    in.ignore(1, '\n');
    std::string failure(1024, '\0');
    in.read(failure.data(), static_cast<std::streamsize>(failure.size()));
    failure.resize(static_cast<std::size_t>(in.gcount()));
    return {RefreshTime{std::chrono::seconds{attempt}}, RefreshTime{std::chrono::seconds{success}},
            std::move(failure)};
}

void writeRefreshStatus(const std::filesystem::path& source, const RefreshStatus& status) {
    const auto text = "BBN_REFRESH_1 " + std::to_string(status.lastAttempt.time_since_epoch().count()) + " " +
                      std::to_string(status.lastSuccess.time_since_epoch().count()) + '\n' +
                      status.failure.substr(0, 1024);
    const auto bytes = std::span{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
    publishFile(statusPath(source), {bytes});
}

void noteRefresh(const std::filesystem::path& source, std::string failure) {
    auto status = readRefreshStatus(source);
    status.lastAttempt = std::max(refreshNow(), status.lastSuccess);
    if (failure.empty()) status.lastSuccess = status.lastAttempt;
    status.failure = std::move(failure);
    try {
        writeRefreshStatus(source, status);
    } catch (const std::exception&) {
        // Status is auxiliary. A full or read-only cache must not discard
        // a previously saved entry or invalidate a download in use.
    }
}

} // namespace chart
