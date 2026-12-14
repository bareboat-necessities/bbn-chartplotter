/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/noaa_session.hpp"
#include "cache/cache_file.hpp"
#include "core/navigation.hpp"
#include "noaa/noaa_cell.hpp"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;
constexpr auto sessionMagic = "NOAA-INTERACTIVE-VIEW-2";

bool validView(const View& view) {
    return std::isfinite(view.metersPerPixel) && view.metersPerPixel > 0.0 && view.metersPerPixel <= worldWidth &&
           std::abs(view.center.x) <= worldWidth * 0.5 && std::abs(view.center.y) <= worldWidth * 0.5 &&
           std::abs(view.rotation) <= 180.0 && view.tilt >= 0.0 && view.tilt <= maximumViewTilt;
}

} // namespace

std::optional<NoaaSession> readNoaaSession(const fs::path& cacheDirectory) {
    const auto path = cacheDirectory / "last-noaa-view";
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) ||
        fs::file_size(path, error) > 1024 || error) {
        return std::nullopt;
    }
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    NoaaSession session;
    auto& view = session.view;
    std::string format;
    std::size_t count{};
    if (!(input >> format >> view.center.x >> view.center.y >> view.metersPerPixel)) {
        return std::nullopt;
    }
    if (format != sessionMagic || !(input >> view.rotation >> view.tilt)) return std::nullopt;
    if (!(input >> count) || !validView(view) || count > maxNoaaSessionCells) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < count; ++i) {
        std::string cell;
        if (!(input >> cell)) return std::nullopt;
        try {
            session.cells.push_back(normalizeNoaaCell(cell));
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
    }
    if (input >> format || input.bad()) return std::nullopt;
    return session;
}

void writeNoaaSession(const fs::path& cacheDirectory, const NoaaSession& session) {
    if (!validView(session.view) || session.cells.size() > maxNoaaSessionCells) {
        throw std::runtime_error("Invalid NOAA session view or cell count");
    }
    StagedFile publication(cacheDirectory / "last-noaa-view");
    std::ofstream output(publication.path());
    output.imbue(std::locale::classic());
    output.exceptions(std::ios::badbit | std::ios::failbit);
    const auto& view = session.view;
    output << sessionMagic << '\n' << std::setprecision(std::numeric_limits<double>::max_digits10)
           << view.center.x << ' ' << view.center.y << ' ' << view.metersPerPixel << ' '
           << view.rotation << ' ' << view.tilt << ' ' << session.cells.size() << '\n';
    for (const auto& cell : session.cells) output << normalizeNoaaCell(cell) << '\n';
    output.close();
    publication.publish();
}

} // namespace chart
