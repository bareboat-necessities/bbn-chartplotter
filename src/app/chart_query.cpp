/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"

#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>

namespace {

constexpr std::string_view usage =
    "Usage: chart-query DATABASE search [TEXT] [TYPE]\n"
    "       chart-query DATABASE nearby LONGITUDE LATITUDE RADIUS_NM [TYPE]\n"
    "Use an S-101 class name or an S-57 acronym for TYPE. Quote text with spaces.\n";

double number(std::string_view value) {
    double parsed{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) {
        throw std::invalid_argument("Invalid number: " + std::string(value));
    }
    return parsed;
}

void print(const chart::FeatureSearchResult& feature) {
    std::cout << feature.cell << '\t' << feature.type << '\t' << std::quoted(feature.name) << '\t'
              << feature.sourceId << '\n';
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    const auto command = argc > 2 ? std::string_view(argv[2]) : std::string_view{};
    const bool search = command == "search" && argc <= 5;
    const bool nearby = command == "nearby" && argc >= 6 && argc <= 7;
    if (!search && !nearby) {
        std::cerr << usage;
        return 2;
    }
    try {
        const chart::FeatureStore store(argv[1], chart::FeatureStore::Mode::readOnly);
        if (search) {
            const chart::FeatureSearch query{argc >= 4 ? argv[3] : "", argc >= 5 ? argv[4] : "", {}};
            for (const auto& feature : store.search(query)) print(feature);
        } else {
            for (const auto& match : store.nearby(number(argv[3]), number(argv[4]), number(argv[5]),
                                                   argc == 7 ? argv[6] : "")) {
                std::cout << std::fixed << std::setprecision(3) << match.distanceNm << '\t';
                print(match.feature);
            }
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
