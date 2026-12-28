/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/magnification.hpp>
#include "cache/cache_file.hpp"

#include <fstream>
#include <locale>
#include <string>
#include <system_error>

namespace chart::app {
namespace {
namespace fs = std::filesystem;

constexpr auto fileName = "magnification";
constexpr auto format = "MAGNIFICATION-1";

} // namespace

std::optional<Magnification> readMagnification(const fs::path& cacheDirectory) {
    const auto path = cacheDirectory / fileName;
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) || fs::file_size(path, error) > 256 || error) return {};
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    std::string magic, rest;
    double factor{}, symbols{}, buttons{};
    if (!(input >> magic >> factor >> symbols >> buttons) || magic != format || input >> rest) return {};
    const auto valid = [](double value) { return value >= 1 && value <= maximumMagnification; };
    // Zero follows the factor.
    if (!valid(factor) || (symbols != 0 && !valid(symbols)) || (buttons != 0 && !valid(buttons))) return {};
    Magnification result{factor};
    if (symbols != 0) result.symbols = symbols;
    if (buttons != 0) result.buttons = buttons;
    return result;
}

void writeMagnification(const fs::path& cacheDirectory, const Magnification& magnification) {
    StagedFile publication(cacheDirectory / fileName);
    std::ofstream output(publication.path());
    output.imbue(std::locale::classic());
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << format << '\n' << magnification.factor << ' ' << magnification.symbols.value_or(0) << ' '
           << magnification.buttons.value_or(0) << '\n';
    output.close();
    publication.publish();
}

} // namespace chart::app
