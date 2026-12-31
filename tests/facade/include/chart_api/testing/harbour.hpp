#pragma once
#include <chart_api/chart/common.hpp>
#include <filesystem>
#include <functional>

namespace chart_api::testing {
// Exercise the recovery path while another client owns the writer lock.
void withBusyLibrary(const std::filesystem::path &, const std::function<void()> &);
enum class Edition { one, longNote, unknown, shortNote, shoal };
// Synthetic chart editions for exercising route validation without downloads.
void harbour(const std::filesystem::path &, Edition, chart::GeoPosition berth = {});
}
