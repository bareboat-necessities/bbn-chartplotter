/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "charts/inventory_store.hpp"
#include "charts/navigation_queries.hpp"
#include "charts/supporting_text.hpp"
#include "downloader/chart_provider.hpp"
#include "cache/freshness.hpp"
#include "enc/osea.hpp"
#include "enc/s101_text.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <span>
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
    "       chart-query INVENTORY inventory [COLLECTION [IDENTITY [LIMIT]]]\n"
    "Options: --type CLASS --limit N --candidate-limit N --shallow-metres M --all-pages\n"
    "         --text [--cache-dir DIRECTORY] (supporting TXTDSC/NTXTDS documents; 64 KiB per object)\n"
    "         --language CODE (text of S-101 charts in every command, for example fr; English by default)\n"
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
        std::string_view provider = "unknown";
        if (cell.provider == chart::ChartProvider::noaa) provider = "NOAA";
        else if (cell.provider == chart::ChartProvider::local) provider = "local";
        else if (std::ranges::find(chart::activeChartProviders, cell.provider) != chart::activeChartProviders.end()) {
            provider = chart::chartProvider(cell.provider).id;
        }
        field("provider", provider);
        field("source", cell.source.generic_string());
        field("member", cell.member);
        field("cell", cell.cell);
        field("standard", revision->standard);
        field("edition", cell.edition);
        field("update", cell.update);
        field("producer", revision->producer);
        field("publicationDate", cell.issueDate);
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

void print(const chart::SpatialMetadata& metadata, std::string_view scope, std::size_t index) {
    for (const auto& field : metadata.fields) {
        for (const auto& observation : field.observations) {
            std::cout << "metadata\t" << scope << '\t' << index << '\t'
                      << chart::metadataCategoryName(field.category) << '\t'
                      << chart::metadataMethodName(observation.method) << '\t'
                      << (field.ambiguous ? "conflicting" : field.incomplete ? "incomplete" : "resolved") << '\t'
                      << std::quoted(observation.attribute) << '\t'
                      << std::quoted(chart::attributeText(observation.value)) << '\t';
            if (observation.record) std::cout << std::quoted(observation.record->sourceId);
            std::cout << '\t';
            if (observation.ordinal) std::cout << *observation.ordinal;
            std::cout << '\n';
        }
    }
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
    for (std::size_t index = 0; index < match.chartedValues.size(); ++index) {
        const auto& value = match.chartedValues[index];
        std::cout << "charted\t" << valueNames.at(static_cast<std::size_t>(value.kind)) << '\t';
        if (value.value) std::cout << *value.value;
        else std::cout << "unknown";
        if (value.upperValue) std::cout << '\t' << *value.upperValue;
        std::cout << '\t' << value.units << '\t' << value.datum << '\t' << value.sourceAttribute
                  << '\t' << (value.datumIsDatasetDefault ? "dataset-datum" : "record-datum")
                  << '\t' << (value.uncertain ? "uncertain" : "");
        if (value.position) std::cout << '\t' << value.position->longitude << '\t' << value.position->latitude;
        std::cout << '\n';
        if (value.metadata) print(*value.metadata, "observation", index);
    }
    constexpr std::string_view hex = "0123456789abcdef";
    for (std::size_t index = 0; index < match.metadataRegions.size(); ++index) {
        const auto& region = match.metadataRegions[index];
        std::cout << "region\t" << index << '\t';
        if (region.geometry.empty()) {
            std::cout << "point";
            if (match.nearestPoint) {
                std::cout << '\t' << match.nearestPoint->longitude << '\t' << match.nearestPoint->latitude;
            }
        } else {
            std::cout << "wkb\t";
            for (const auto byte : region.geometry) std::cout << hex[byte >> 4] << hex[byte & 15];
        }
        std::cout << '\n';
        print(region.metadata, "region", index);
    }
    for (const auto& field : match.record.sourceAttributes) {
        std::cout << "source-attribute\t" << field.code << '\t' << std::quoted(chart::attributeText(field.value())) << '\n';
    }
    for (const auto& link : match.links) {
        std::cout << "association\t" << link.link.association << '\t' << link.link.role << '\t'
                  << link.link.targetLayer << '\t' << link.link.targetId << '\t'
                  << (link.resolution == chart::LinkResolution::resolved ? "resolved" :
                      link.resolution == chart::LinkResolution::missing ? "missing" : "ambiguous") << '\n';
    }
}

void printSupportingText(const chart::NavigationMatch& match, const std::filesystem::path& cache,
                         const std::filesystem::path& database,
                         const std::shared_ptr<chart::ResourceManager>& resources, std::string_view language) {
    if (!chart::hasSupportingTextReferences(match.record)) return;
    const chart::DatasetGeneration generation(cache, match.dataset.version, database);
    const auto text = chart::readSupportingText(generation, match.dataset.metadata, match.record,
                                               {.resources = resources, .language = language});
    for (const auto& document : text.documents) {
        std::cout << "{\"supportingText\":";
        jsonString(document.reference);
        field("recordId", match.record.sourceId);
        field("cell", match.dataset.metadata.cell);
        field("fingerprint", match.dataset.version.fingerprint);
        field("attribute", document.sourceAttribute);
        field("status", chart::supportingTextStatusName(document.status));
        field("encoding", document.encoding);
        if (!document.member.empty()) field("member", document.member);
        std::cout << ",\"truncated\":" << (document.truncated ? "true" : "false");
        field("text", document.text);
        std::cout << "}\n";
    }
    if (text.referenceLimit) std::cout << "issue\tsupporting-text-reference-limit\n";
}

// The S-101 record and the contacts, hours and notices it refers to, in words.
void printDetails(const chart::FeatureStore& store, const chart::DatasetVersionRef& version, const chart::ChartFeature& feature,
                  const std::vector<chart::ResolvedFeatureLink>& links, std::string_view language) {
    const auto print = [&](const chart::ChartFeature& record) {
        for (const auto& line : chart::describeRecord(record.attributes, language)) {
            std::cout << "detail\t" << record.type << '\t' << std::quoted(line) << '\n';
        }
    };
    print(feature);
    for (const auto& link : links) {
        if (link.link.kind != chart::RecordKind::information || !link.target) continue;
        if (const auto record = store.record(version, *link.target)) print(*record);
    }
}

int navigation(const chart::FeatureStore& store, std::string_view command, int argc, char* argv[], std::string_view language) {
    using enum chart::NavigationQueryKind;
    chart::NavigationQuery query;
    query.resources = std::make_shared<chart::ResourceManager>();
    bool allPages = false;
    bool supportingText = false;
    auto textCache = std::filesystem::absolute(argv[1]).parent_path();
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
        else if (argument == "--text") supportingText = true;
        else if (argument == "--cache-dir" || argument == "--cache") textCache = take();
        else throw std::invalid_argument("Unknown query option: " + std::string(argument));
    }
    std::cout << std::setprecision(12);
    bool complete = true;
    do {
        const auto result = chart::queryNavigation(store, query);
        for (const auto& match : result.matches) {
            print(match);
            if (chart::isNativeS101(match.dataset.metadata)) {
                printDetails(store, match.dataset.version, match.record, match.links, language);
            }
            if (supportingText) printSupportingText(match, textCache, argv[1], query.resources, language);
        }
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
    chart::platform::initializeRuntime();
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    auto language = chart::s101Language("en");
    const std::span arguments(argv, static_cast<std::size_t>(argc));
    if (const auto option = std::ranges::find(arguments, "--language", [](const char* text) { return std::string_view(text); });
        arguments.end() - option >= 2) {
        language = chart::s101Language(option[1]);
        std::rotate(option, option + 2, arguments.end());
        argc -= 2;
    }
    const auto command = argc > 2 ? std::string_view(argv[2]) : std::string_view{};
    const bool search = command == "search" && argc <= 5;
    const bool nearby = command == "nearby" && argc >= 6 && argc <= 7;
    const bool analytical = command == "point" || command == "polyline" || command == "polygon" ||
                            command == "corridor" || command == "nearest";
    const bool inventory = command == "inventory" && argc <= 6;
    if (!search && !nearby && !analytical && !inventory) {
        std::cerr << usage;
        return 2;
    }
    try {
        if (inventory) {
            const std::filesystem::path path(argv[1]);
            if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("Chart inventory does not exist");
            const chart::InventoryStore store(path);
            const auto limit = argc == 6 ? parseNumber<std::size_t>(argv[5]) : 100;
            std::cout << std::setprecision(17);
            for (const auto& entry : store.lifecycle(argc >= 4 ? argv[3] : "", argc >= 5 ? argv[4] : "", limit)) {
                print(entry);
            }
            return 0;
        }
        const chart::FeatureStore store(argv[1], chart::FeatureStore::Mode::readOnly);
        if (analytical) return navigation(store, command, argc, argv, language);
        if (search) {
            const chart::FeatureSearch query{argc >= 4 ? argv[3] : "", argc >= 5 ? argv[4] : "", {}};
            for (const auto& feature : store.search(query)) {
                print(feature);
                const auto version = feature.datasetVersion();
                const auto dataset = store.metadata(version);
                if (!dataset || !chart::isNativeS101(dataset->metadata)) continue;
                const chart::ChartRecordKey key{chart::RecordKind::feature, feature.sourceId, feature.sourceType};
                const auto record = store.record(version, key);
                const auto links = store.resolveLinks(version, key);
                if (record && links) printDetails(store, version, *record, *links, language);
            }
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
