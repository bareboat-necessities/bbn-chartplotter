/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/navigation_queries.hpp"

#include <array>
#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>

namespace {

constexpr std::string_view usage =
    "Usage: chart-query DATABASE search [TEXT] [TYPE]\n"
    "       chart-query DATABASE nearby LONGITUDE LATITUDE RADIUS_NM [TYPE]\n"
    "       chart-query DATABASE point LONGITUDE LATITUDE [OPTIONS]\n"
    "       chart-query DATABASE nearest LONGITUDE LATITUDE RADIUS_NM [OPTIONS]\n"
    "       chart-query DATABASE polyline LON,LAT LON,LAT ... [OPTIONS]\n"
    "       chart-query DATABASE polygon LON,LAT LON,LAT LON,LAT ... [OPTIONS]\n"
    "       chart-query DATABASE corridor HALF_WIDTH_NM LON,LAT LON,LAT ... [OPTIONS]\n"
    "Options: --type CLASS --limit N --candidate-limit N --shallow-metres M --all-pages\n"
    "Use an S-101 class name or an S-57 acronym for TYPE. Quote text with spaces.\n";

constexpr auto issueNames = std::to_array<std::string_view>({
    "cancelled", "candidate-limit", "result-limit", "catalogue-changed", "invalid-geometry",
    "incomplete-model", "coverage-gap", "uncertain-coverage", "incomplete-attributes", "resource-pressure",
    "coverage-candidate-limit", "query-queue-unavailable", "metric-projection-limit", "cursor-scope-mismatch"
});
constexpr auto coverageNames = std::to_array<std::string_view>({"covered", "partial", "uncovered", "unknown"});
constexpr auto valueNames = std::to_array<std::string_view>({
    "sounding", "depth-area-limits", "depth-contour", "least-depth", "reported-depth",
    "clearance-at-unknown-least-depth", "vertical-clearance", "unknown-depth"
});
constexpr auto roleNames = std::to_array<std::string_view>({
    "land", "drying-area", "depth-area", "shallow-depth-area", "underwater-danger", "restricted-area", "prohibited-area",
    "overhead", "traffic-separation", "anchorage", "quality", "datum", "other"
});
constexpr auto depthNames = std::to_array<std::string_view>({"unknown", "charted-values", "incomplete"});

template<typename Number>
Number parseNumber(std::string_view value) {
    Number parsed{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) {
        throw std::invalid_argument("Invalid number: " + std::string(value));
    }
    return parsed;
}

chart::GeoPoint point(std::string_view value) {
    const auto comma = value.find(',');
    if (comma == std::string_view::npos) throw std::invalid_argument("Expected LONGITUDE,LATITUDE");
    return {parseNumber<double>(value.substr(0, comma)), parseNumber<double>(value.substr(comma + 1))};
}

void print(const chart::FeatureSearchResult& feature) {
    std::cout << feature.cell << '\t' << feature.type << '\t' << std::quoted(feature.name) << '\t'
              << feature.sourceId << '\n';
}

void print(const chart::NavigationMatch& match) {
    const auto& metadata = match.dataset.metadata;
    const auto& version = match.dataset.version;
    std::cout << "object\t" << metadata.cell << '\t' << metadata.producer << '\t'
              << metadata.edition << '\t' << metadata.update << '\t' << version.fingerprint << '\t';
    print(match.feature);
    for (const auto role : match.roles) {
        std::cout << "role\t" << roleNames.at(static_cast<std::size_t>(role)) << '\n';
    }
    if (match.nearestPoint && match.distanceMetres) {
        std::cout << "nearest\t" << *match.distanceMetres << "\tm\t" << match.nearestPoint->longitude
                  << '\t' << match.nearestPoint->latitude << '\n';
    }
    for (const auto& value : match.chartedValues) {
        std::cout << "charted\t" << valueNames.at(static_cast<std::size_t>(value.kind)) << '\t';
        if (value.value) std::cout << *value.value;
        else std::cout << "unknown";
        if (value.upperValue) std::cout << '\t' << *value.upperValue;
        std::cout << '\t' << value.units << '\t' << value.datum << '\t' << value.sourceAttribute
                  << '\t' << (value.datumIsDatasetDefault ? "dataset-datum" : "record-datum")
                  << '\t' << (value.uncertain ? "uncertain" : "");
        if (value.position) std::cout << '\t' << value.position->longitude << '\t' << value.position->latitude;
        std::cout << '\n';
    }
    for (const auto& field : match.record.sourceAttributes) {
        std::cout << "source-attribute\t" << field.code << '\t' << std::quoted(chart::attributeText(field.value)) << '\n';
    }
    for (const auto& link : match.links) {
        std::cout << "association\t" << link.link.association << '\t' << link.link.role << '\t'
                  << link.link.targetLayer << '\t' << link.link.targetId << '\t'
                  << (link.resolution == chart::LinkResolution::resolved ? "resolved" :
                      link.resolution == chart::LinkResolution::missing ? "missing" : "ambiguous") << '\n';
    }
}

int navigation(const chart::FeatureStore& store, std::string_view command, int argc, char* argv[]) {
    using enum chart::NavigationQueryKind;
    chart::NavigationQuery query;
    query.resources = std::make_shared<chart::ResourceManager>();
    bool allPages = false;
    int i = 3;
    const auto take = [&] {
        if (i == argc || std::string_view(argv[i]).starts_with("--")) throw std::invalid_argument("Missing query argument");
        return std::string_view(argv[i++]);
    };
    if (command == "point" || command == "nearest") {
        query.kind = command == "point" ? point : nearest;
        query.points.push_back({parseNumber<double>(take()), parseNumber<double>(take())});
        if (query.kind == nearest) query.radiusMetres = parseNumber<double>(take()) * 1852;
    } else {
        query.kind = command == "polyline" ? polyline : command == "polygon" ? polygon : corridor;
        if (query.kind == corridor) query.radiusMetres = parseNumber<double>(take()) * 1852;
        while (i < argc && !std::string_view(argv[i]).starts_with("--")) query.points.push_back(::point(take()));
    }
    while (i < argc) {
        const std::string_view argument = argv[i++];
        if (argument == "--type") query.featureClass = take();
        else if (argument == "--limit") query.limit = parseNumber<std::size_t>(take());
        else if (argument == "--candidate-limit") query.candidateLimit = parseNumber<std::size_t>(take());
        else if (argument == "--shallow-metres") query.shallowDepthMetres = parseNumber<double>(take());
        else if (argument == "--all-pages") allPages = true;
        else throw std::invalid_argument("Unknown query option: " + std::string(argument));
    }
    std::cout << std::setprecision(12);
    bool complete = true;
    do {
        const auto result = chart::queryNavigation(store, query);
        for (const auto& match : result.matches) print(match);
        std::cout << "depth-information\t" << depthNames.at(static_cast<std::size_t>(result.depth)) << '\n';
        const bool more = result.next && allPages &&
            std::ranges::find(result.issues, chart::NavigationQueryIssue::resourcePressure) == result.issues.end();
        if (!more) {
            std::cout << "coverage\t" << coverageNames.at(static_cast<std::size_t>(result.coverage)) << '\n';
            for (const auto& source : result.coverageSources) {
                std::cout << "coverage-source\t" << source.metadata.cell << '\t' << source.metadata.producer << '\t'
                          << source.metadata.edition << '\t' << source.metadata.update << '\t'
                          << source.version.fingerprint << '\t' << source.metadata.compilationScale << '\n';
            }
            for (const auto& gap : result.coverageGaps) {
                std::cout << "coverage-gap\t" << gap.longitude << '\t' << gap.latitude << '\n';
            }
        }
        for (const auto issue : result.issues) {
            if (more && (issue == chart::NavigationQueryIssue::resultLimit ||
                         issue == chart::NavigationQueryIssue::candidateLimit)) continue;
            complete = false;
            std::cout << "issue\t" << issueNames.at(static_cast<std::size_t>(issue)) << '\n';
        }
        query.cursor = more ? result.next : std::nullopt;
    } while (query.cursor);
    return complete ? 0 : 3;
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
    const bool analytical = command == "point" || command == "polyline" || command == "polygon" ||
                            command == "corridor" || command == "nearest";
    if (!search && !nearby && !analytical) {
        std::cerr << usage;
        return 2;
    }
    try {
        const chart::FeatureStore store(argv[1], chart::FeatureStore::Mode::readOnly);
        if (analytical) return navigation(store, command, argc, argv);
        if (search) {
            const chart::FeatureSearch query{argc >= 4 ? argv[3] : "", argc >= 5 ? argv[4] : "", {}};
            for (const auto& feature : store.search(query)) print(feature);
        } else {
            for (const auto& match : store.nearby(parseNumber<double>(argv[3]), parseNumber<double>(argv[4]),
                                                   parseNumber<double>(argv[5]), argc == 7 ? argv[6] : "")) {
                std::cout << std::fixed << std::setprecision(3) << match.distanceNm << '\t';
                print(match.feature);
            }
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
