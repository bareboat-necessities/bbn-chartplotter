/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#include "noaa/freshness.hpp"

#include <array>
#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {

constexpr std::string_view usage =
    "Usage: chart-query DATABASE search [TEXT] [TYPE]\n"
    "       chart-query DATABASE nearby LONGITUDE LATITUDE RADIUS_NM [TYPE]\n"
    "       chart-query INVENTORY inventory [COLLECTION [IDENTITY [LIMIT]]]\n"
    "Use an S-101 class name or an S-57 acronym for TYPE. Quote text with spaces.\n";

template<class Number = double>
Number number(std::string_view value) {
    Number parsed{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) {
        throw std::invalid_argument("Invalid number: " + std::string(value));
    }
    return parsed;
}

void jsonString(std::string_view value) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::cout << '"';
    for (const unsigned char ch : value) {
        if (ch == '"' || ch == '\\') std::cout << '\\' << static_cast<char>(ch);
        else if (ch < 32) std::cout << "\\u00" << digits[ch >> 4] << digits[ch & 15];
        else std::cout << static_cast<char>(ch);
    }
    std::cout << '"';
}

void field(std::string_view name, std::string_view value) {
    std::cout << ',';
    jsonString(name);
    std::cout << ':';
    jsonString(value);
}

void boundsJson(chart::Bounds bounds) {
    std::cout << '[' << bounds.west << ',' << bounds.south << ',' << bounds.east << ',' << bounds.north << ']';
}

void print(const chart::InventoryLifecycle& entry) {
    std::cout << "{\"collection\":";
    jsonString(entry.key.collection);
    field("identity", entry.key.identity);
    field("fingerprint", entry.key.fingerprint);
    std::cout << ",\"withdrawn\":" << (entry.withdrawn ? "true" : "false") << ",\"lastAccess\":" << entry.lastAccess;
    if (const auto& revision = entry.revision) {
        const auto& cell = revision->cell;
        const auto status = chart::readRefreshStatus(cell.source);
        constexpr std::array qualities{"extent", "provider-polygon", "cell-polygon"};
        field("provider", cell.provider == chart::ChartProvider::noaa ? "NOAA" : "local");
        field("source", cell.source.generic_string());
        field("member", cell.member);
        field("cell", cell.cell);
        field("standard", revision->standard);
        field("edition", cell.edition);
        field("update", cell.update);
        field("producer", revision->producer);
        field("publicationDate", revision->issueDate);
        field("updateDate", revision->updateDate);
        field("qualitySummary", revision->qualitySummary);
        field("providerFingerprint", revision->providerFingerprint);
        field("catalogueStatusDetail", revision->statusDetail);
        field("horizontalCrs", revision->horizontalCrs);
        field("soundingDatum", revision->soundingDatum);
        field("elevationDatum", revision->elevationDatum);
        field("soundingUnits", revision->soundingUnits);
        field("elevationUnits", revision->elevationUnits);
        field("generationManifest", revision->generationManifest.generic_string());
        field("coverageQuality", qualities.at(static_cast<std::size_t>(revision->quality)));
        field("refreshFailure", status.failure);
        std::cout << ",\"compilationScale\":" << cell.compilationScale << ",\"usageBand\":" << cell.usageBand
                  << ",\"sourceBytes\":" << revision->sourceBytes << ",\"publication\":" << revision->publication
                  << ",\"lastRefreshAttempt\":" << status.lastAttempt.time_since_epoch().count()
                  << ",\"lastRefreshSuccess\":" << status.lastSuccess.time_since_epoch().count()
                  << ",\"coverage\":[";
        bool first = true;
        if (revision->polygons.empty()) {
            for (const auto& box : cell.coverage) {
                if (!std::exchange(first, false)) std::cout << ',';
                std::cout << "{\"bounds\":";
                boundsJson(box);
                std::cout << '}';
            }
        } else {
            constexpr std::string_view digits = "0123456789abcdef";
            for (const auto& polygon : revision->polygons) {
                if (!std::exchange(first, false)) std::cout << ',';
                std::cout << "{\"bounds\":";
                boundsJson(polygon.envelope);
                std::cout << ",\"excluded\":" << (polygon.exclusion ? "true" : "false") << ",\"wkb\":\"";
                for (const auto byte : polygon.wkb) std::cout << digits[byte >> 4] << digits[byte & 15];
                std::cout << "\"}";
            }
        }
        std::cout << ']';
    }
    std::cout << ",\"observations\":[";
    bool first = true;
    for (const auto& item : entry.observations) {
        if (!std::exchange(first, false)) std::cout << ',';
        std::cout << "{\"dimension\":";
        jsonString(chart::lifecycleDimension(item.state));
        field("state", chart::lifecycleStateName(item.state));
        field("configuration", item.configuration);
        field("detail", item.detail);
        field("artifact", item.artifact.generic_string());
        std::cout << ",\"bytes\":" << item.bytes << ",\"changed\":" << item.changed
                  << ",\"retryAfter\":" << item.retryAfter << '}';
    }
    std::cout << "]}\n";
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
    const bool inventory = command == "inventory" && argc <= 6;
    if (!search && !nearby && !inventory) {
        std::cerr << usage;
        return 2;
    }
    try {
        if (inventory) {
            const std::filesystem::path path(argv[1]);
            if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("Chart inventory does not exist");
            const chart::InventoryStore store(path);
            const auto limit = argc == 6 ? number<std::size_t>(argv[5]) : 100;
            std::cout << std::setprecision(17);
            for (const auto& entry : store.lifecycle(argc >= 4 ? argv[3] : "", argc >= 5 ? argv[4] : "", limit)) {
                print(entry);
            }
            return 0;
        }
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
