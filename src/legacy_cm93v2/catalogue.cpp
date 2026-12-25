/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "legacy_cm93v2/catalogue.hpp"

#include "cache/cache_file.hpp"
#include "cache/source_fingerprint.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "legacy_cm93v2/grid.hpp"

#include <nlohmann/json.hpp>

#include <span>
#include <stdexcept>

namespace chart {
namespace cm93 {
namespace {

using Json = nlohmann::json;

constexpr std::string_view format = "bbn-cm93-catalogue-1";

ProviderCell readCell(const Json& entry) {
    CellDescription description;
    description.issueDate = entry.value("date", "");
    for (const auto& box : entry.at("coverage")) {
        const auto [west, south, east, north] = box.get<std::array<double, 4>>();
        const Bounds bounds{west, south, east, north};
        if (!bounds.valid()) throw std::runtime_error("invalid coverage");
        description.coverage.push_back(bounds);
    }
    auto name = entry.at("cell").get<std::string>();
    auto version = entry.at("version").get<std::string>();
    if (!cellScale(name) || description.coverage.empty() || !isCacheDigest(version)) throw std::runtime_error("invalid cell");
    return catalogueCell(std::move(name), std::move(description), std::move(version), entry.at("bytes").get<std::uint64_t>());
}

} // namespace

ProviderCell catalogueCell(std::string name, CellDescription description, std::string version, std::uint64_t packageBytes) {
    const auto& scale = *cellScale(name);
    ProviderCell cell;
    cell.provider = ChartProvider::cm93;
    cell.producer = ChartProducer::cm93;
    cell.packageSource = PackageSource::cachedArchive;
    cell.packageId = name;
    cell.packageVersion = std::move(version);
    cell.packageBytes = packageBytes;
    cell.cell = std::move(name);
    cell.issueDate = std::move(description.issueDate);
    cell.coverage = std::move(description.coverage);
    cell.compilationScale = scale.denominator;
    cell.usage = scale.usageBand;
    return cell;
}

Catalogue openCatalogue(const std::filesystem::path& path, std::stop_token stop) {
    Catalogue catalogue;
    if (!std::filesystem::exists(path)) return catalogue;
    for (auto& cell : readCm93Catalogue(path, stop)) {
        auto name = cell.cell;
        catalogue.insert_or_assign(std::move(name), std::move(cell));
    }
    return catalogue;
}

void writeCatalogue(const std::filesystem::path& path, const Catalogue& catalogue) {
    auto cells = Json::array();
    for (const auto& [name, cell] : catalogue) {
        auto coverage = Json::array();
        for (const auto& box : cell.coverage) coverage.push_back({box.west, box.south, box.east, box.north});
        cells.push_back({{"cell", name}, {"date", cell.issueDate}, {"version", cell.packageVersion},
                         {"bytes", cell.packageBytes}, {"coverage", std::move(coverage)}});
    }
    const auto text = Json{{"format", format}, {"cells", std::move(cells)}}.dump();
    publishFile(path, {std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())}, true);
}

} // namespace cm93

std::vector<ProviderCell> readCm93Catalogue(const std::filesystem::path& path, std::stop_token stop) try {
    const auto bytes = readWholeFile(path, chartProvider(ChartProvider::cm93).catalogLimit);
    const auto document = cm93::Json::parse(bytes);
    if (document.at("format").get<std::string>() != cm93::format) throw std::runtime_error("unknown format");
    std::vector<ProviderCell> cells;
    for (const auto& entry : document.at("cells")) {
        if (stop.stop_requested()) throw std::runtime_error("canceled");
        cells.push_back(cm93::readCell(entry));
    }
    return cells;
} catch (const std::exception& error) {
    throw std::runtime_error("Cannot read CM93 catalogue " + path.string() + " (" + error.what() + ')');
}

} // namespace chart
