#include <chart_api/chart/marks.hpp>
#include "cache/cache_file.hpp"
#include "platform/files.hpp"
#include <fstream>
#include <format>
namespace chart {
namespace {
constexpr auto fileName = "man-overboard";
constexpr auto format = "MAN-OVERBOARD-1";
} // namespace

std::optional<ManOverboardMark> readManOverboard(const std::filesystem::path& cacheDirectory) {
    namespace fs = std::filesystem;
    const auto path = cacheDirectory / fileName;
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) || fs::file_size(path, error) > 256 || error) return {};
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    std::string magic, rest;
    long long pressed{}, age{};
    int positions{};
    if (!(input >> magic >> pressed >> age >> positions) || magic != format || positions < 0 || positions > 1) return {};
    GeoPoint point;
    if (positions && !(input >> point.latitude >> point.longitude)) return {};
    // Dates from 1970 to 2100, which also rules out an overflow.
    if (input >> rest || pressed < 0 || pressed > 4'102'444'800'000 || age < 0 || age > maximumMarkFixAge.count() ||
        !(std::abs(point.latitude) <= 90) || !(std::abs(point.longitude) <= 180)) return {};
    return ManOverboardMark{UtcTime{std::chrono::milliseconds{pressed}},
                            positions ? std::optional{point} : std::nullopt, std::chrono::seconds{age}};
}

void writeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& mark) {
    auto text = std::format("{}\n{} {} {}", format, mark.pressed.time_since_epoch().count(), mark.fixAge.count(),
                            mark.position ? 1 : 0);
    if (mark.position) text += std::format(" {:.9f} {:.9f}", mark.position->latitude, mark.position->longitude);
    text += '\n';
    publishFile(cacheDirectory / fileName, {{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}}, true);
    platform::syncDirectory(cacheDirectory);
}

void removeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& ended) {
    if (const auto stored = readManOverboard(cacheDirectory); stored && stored->pressed != ended.pressed) return;
    std::filesystem::remove(cacheDirectory / fileName);
    // Even if the file was gone already, because an earlier try may have failed after that.
    platform::syncDirectory(cacheDirectory);
}

}
