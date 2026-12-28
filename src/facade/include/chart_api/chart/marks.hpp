#pragma once
#include "daylight.hpp"
#include <filesystem>
#include <optional>
namespace chart {
inline constexpr std::chrono::seconds maximumMarkFixAge{120};
// Where and when a person went over the side.
struct ManOverboardMark {
    UtcTime pressed{};
    // Empty until somebody sets it on the chart, when there was no usable GPS position.
    std::optional<GeoPoint> position{};
    // Age of an old or lost GPS position. Zero for a current one, or a place set on the chart.
    std::chrono::seconds fixAge{};

    bool operator==(const ManOverboardMark&) const = default;
};

// The mark of the last session, kept beside its last view until it is ended. Once
// they return, a write and a removal survive a power cut.
[[nodiscard]] std::optional<ManOverboardMark> readManOverboard(const std::filesystem::path& cacheDirectory);
void writeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& mark);
// Leaves a mark that another viewer has started since.
void removeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& ended);

}
namespace chart_api::chart {
using ::chart::ManOverboardMark;
using ::chart::readManOverboard;
using ::chart::writeManOverboard;
using ::chart::removeManOverboard;
}
