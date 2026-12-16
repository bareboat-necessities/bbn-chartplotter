/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/peru_raster_catalog.hpp"

#include <libxml/HTMLparser.h>
#include <libxml/xpath.h>

#include <algorithm>
#include <fstream>
#include <set>
#include <stdexcept>

namespace chart {
namespace {

constexpr std::string_view downloadPrefix =
    "https://www.dhn.mil.pe/Archivos/cartografia/cartas_raster/cartas/BSB_";
constexpr std::size_t maxRows = 256;
constexpr std::size_t maxFieldBytes = 512;

struct Footprint {
    std::string_view number;
    Bounds bounds;
    unsigned scale;
    std::string_view title;
};

constexpr Footprint footprints[] = {
#include "peru_raster_sheets.inc"
};

constexpr std::string_view sehinavRoot = "https://www.dhn.mil.pe/sehinav/";
constexpr std::string_view riverPath = "archivos/raster/";

[[noreturn]] void invalid(std::string_view message) {
    throw std::runtime_error("Peru raster catalogue: " + std::string(message));
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string field(xmlChar* raw) {
    const std::unique_ptr<xmlChar, decltype(xmlFree)> owner(raw, xmlFree);
    const auto data = raw ? trim(reinterpret_cast<const char*>(raw)) : std::string_view{};
    if (data.empty() || data.size() > maxFieldBytes) invalid("missing or overlong chart field");
    return std::string(data);
}

bool element(const xmlNode* node, const char* name) {
    return node->type == XML_ELEMENT_NODE && xmlStrEqual(node->name, BAD_CAST name);
}

// The publisher reuses filenames and chart numbers, even within one river.
// Only the series and the listing's sheet number identify a package.
ProviderCell makePeruRasterCell(const Footprint& entry) {
    ProviderCell cell;
    cell.cell = entry.number;
    cell.provider = ChartProvider::peru;
    cell.producer = ChartProducer::peru;
    cell.packageId = cell.cell;
    cell.title = entry.title;
    cell.coverage.push_back(entry.bounds);
    cell.compilationScale = entry.scale;
    if (entry.number.starts_with("4101-")) {
        auto sheet = entry.number.substr(5);
        if (sheet.starts_with('0')) sheet.remove_prefix(1);
        cell.packageUrl = std::string(sehinavRoot) + "archivos/raster/amazonas/lamina_" +
                          std::string(sheet) + ".rar";
    } else if (entry.number.starts_with("5301-")) {
        cell.packageUrl = std::string(sehinavRoot) + "archivos/raster/ucayali/lamina_" + cell.cell.substr(5) + ".rar";
    } else {
        cell.packageUrl = std::string(downloadPrefix) + cell.cell + ".rar";
    }
    cell.packageVersion = cell.packageUrl;
    return cell;
}

ProviderCell readRow(const xmlNode* row) {
    std::vector<const xmlNode*> columns;
    for (auto* node = row->children; node; node = node->next) {
        if (node->type != XML_ELEMENT_NODE) continue;
        if (!element(node, "td") || columns.size() == 3) invalid("unexpected chart row");
        columns.push_back(node);
    }
    if (columns.size() != 3) invalid("incomplete chart row");

    const auto number = field(xmlNodeGetContent(columns[0]));
    if (number.size() < 3 || number.size() > 6 || number.find_first_not_of("0123456789") != number.npos) {
        invalid("invalid chart number");
    }
    ProviderCell cell;
    cell.cell = number;
    cell.packageUrl = std::string(downloadPrefix) + number + ".rar";
    cell.title = field(xmlNodeGetContent(columns[1]));
    std::string url;
    for (auto* node = columns[2]->children; node; node = node->next) {
        if (!element(node, "a")) continue;
        if (!url.empty()) invalid("ambiguous chart link");
        url = field(xmlGetProp(node, BAD_CAST "href"));
    }
    if (url != cell.packageUrl) invalid("unexpected chart package URL");
    return cell;
}

using Document = std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)>;

Document readPage(const std::filesystem::path& path, std::stop_token stop) {
    if (stop.stop_requested()) invalid("read canceled");
    std::ifstream input(path, std::ios::binary);
    if (!input) invalid("cannot open downloaded catalogue");
    std::string bytes(peruRasterCatalogueBytes + 1, '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.bad() || input.gcount() > static_cast<std::streamsize>(peruRasterCatalogueBytes)) {
        invalid("catalogue byte limit exceeded or read failed");
    }
    bytes.resize(static_cast<std::size_t>(input.gcount()));
    if (!trim(bytes).ends_with("</html>")) invalid("incomplete catalogue document");

    Document document(
        htmlReadMemory(bytes.data(), static_cast<int>(bytes.size()), nullptr, "UTF-8",
                       HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING | HTML_PARSE_COMPACT),
        &xmlFreeDoc);
    if (!document) invalid("cannot parse catalogue HTML");
    return document;
}

auto nodes(xmlDoc* document, const char* expression) {
    const std::unique_ptr<xmlXPathContext, decltype(&xmlXPathFreeContext)> context(
        xmlXPathNewContext(document), &xmlXPathFreeContext);
    if (!context) invalid("cannot read catalogue table");
    return std::unique_ptr<xmlXPathObject, decltype(&xmlXPathFreeObject)>(
        xmlXPathEvalExpression(BAD_CAST expression, context.get()), &xmlXPathFreeObject);
}

} // namespace

const std::vector<ProviderCell>& peruRasterSheets() {
    static const auto sheets = [] {
        std::vector<ProviderCell> cells;
        for (const auto& footprint : footprints) cells.push_back(makePeruRasterCell(footprint));
        return cells;
    }();
    return sheets;
}

bool peruRasterCoverageIntersects(Bounds view) {
    return std::ranges::any_of(footprints, [&](const auto& entry) {
        return providerCoverageIntersects(entry.bounds, view);
    });
}

std::vector<Bounds> peruRasterHints(const ProviderCatalogue& catalogue) {
    std::vector<Bounds> hints;
    const auto add = [&](const std::string& id) {
        const auto row = catalogue.find(id);
        if (row == catalogue.end()) return;
        const auto& coverage = row->second.coverage;
        hints.insert(hints.end(), coverage.begin(), coverage.end());
    };
    for (const auto& sheet : peruRasterSheets()) add(sheet.id());
    add("peru:4101");
    return hints;
}

std::vector<ProviderCell> cachedPeruRasterPackages(const std::filesystem::path& cache, std::stop_token stop) {
    std::vector<ProviderCell> cells;
    // A retained national 4101 is one local product with all its own cutlines.
    // Never request that large archive or open it beside individual sheets.
    ProviderCell bundle;
    bundle.provider = ChartProvider::peru;
    bundle.producer = ChartProducer::peru;
    bundle.cell = bundle.packageId = "4101";
    bundle.packageSource = PackageSource::cachedArchive;
    std::error_code error;
    const bool bundled = std::filesystem::is_regular_file(providerPackagePath(cache, bundle), error);
    for (const auto& cell : peruRasterSheets()) {
        if (stop.stop_requested()) invalid("cache discovery canceled");
        if (bundled && cell.cell.starts_with("4101-")) {
            bundle.coverage.push_back(cell.coverage.front());
            bundle.compilationScale = cell.compilationScale;
        } else if (std::filesystem::is_regular_file(providerPackagePath(cache, cell), error)) {
            cells.push_back(cell);
        }
    }
    if (bundled) cells.push_back(std::move(bundle));
    return cells;
}

std::vector<ProviderCell> readPeruRasterCatalogue(const std::filesystem::path& path, std::stop_token stop) {
    const auto document = readPage(path, stop);
    const auto table = nodes(document.get(), "//table[thead/tr/th[1][normalize-space(.)='NRO. DE CARTA']"
                                             " and thead/tr/th[2][normalize-space(.)='NOMBRE DE LA CARTA']]/tbody");
    if (!table || !table->nodesetval || table->nodesetval->nodeNr != 1) invalid("expected one chart table");

    std::vector<ProviderCell> cells;
    std::set<std::string> numbers;
    for (auto* row = table->nodesetval->nodeTab[0]->children; row; row = row->next) {
        if (stop.stop_requested()) invalid("read canceled");
        if (!element(row, "tr")) continue;
        if (numbers.size() >= maxRows) invalid("chart count limit exceeded");
        auto cell = readRow(row);
        if (!numbers.insert(cell.cell).second) invalid("duplicate chart number");
        // New listings need a verified spatial seed before background use.
        const auto& sheets = peruRasterSheets();
        const auto found = std::ranges::find(sheets, cell.cell, &ProviderCell::cell);
        if (found == sheets.end()) continue; // Includes the 4101 bundle and unverified 5371.
        cells.push_back(*found);
        cells.back().title = std::move(cell.title);
    }
    if (cells.empty()) invalid("no charts with verified coverage");
    return cells;
}

std::vector<ProviderCell> readSehinavCatalogue(const std::filesystem::path& path, std::stop_token stop) {
    const auto document = readPage(path, stop);
    const auto links = nodes(document.get(), "//a[contains(@href,'archivos/raster/') or contains(@href,'lamina_')]");
    if (!links || !links->nodesetval || links->nodesetval->nodeNr <= 0 ||
        links->nodesetval->nodeNr > static_cast<int>(maxRows)) invalid("invalid river sheet list");

    std::vector<ProviderCell> cells;
    std::set<std::string> seen;
    for (int i = 0; i < links->nodesetval->nodeNr; ++i) {
        if (stop.stop_requested()) invalid("read canceled");
        const auto href = field(xmlGetProp(links->nodesetval->nodeTab[i], BAD_CAST "href"));
        std::string_view relative = href;
        if (relative.starts_with(sehinavRoot)) relative.remove_prefix(sehinavRoot.size());
        else if (relative.starts_with("/sehinav/")) relative.remove_prefix(std::string_view("/sehinav/").size());
        if (!relative.starts_with(riverPath)) invalid("unexpected river package origin or path");
        // SEHINAV lists Ucayali 1..9 without the zero required on the server.
        // Match only those nine alternate spellings, never rewrite arbitrary URLs.
        std::string url = std::string(sehinavRoot) + std::string(relative);
        constexpr std::string_view ucayali = "archivos/raster/ucayali/lamina_";
        if (relative.starts_with(ucayali) && relative.size() == ucayali.size() + 5 &&
            relative.ends_with(".rar") && relative[ucayali.size()] >= '1' && relative[ucayali.size()] <= '9') {
            url.insert(sehinavRoot.size() + ucayali.size(), 1, '0');
        }
        const auto& sheets = peruRasterSheets();
        const auto found = std::ranges::find(sheets, url, &ProviderCell::packageUrl);
        if (found == sheets.end()) invalid("unknown river sheet URL");
        if (!seen.insert(found->cell).second) invalid("duplicate river sheet");
        cells.push_back(*found);
    }
    return cells;
}

} // namespace chart
