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
};

// Seed selection from publisher KAP PLY and KNP/SC headers checked on 2026-12-10.
// The HTML table supplies no coverage, scale or chart dates. The WGS84
// envelopes are rounded outwards and indexed individually for the 25 panels
// in package 4101. The downloaded panels supply their actual cutlines and
// editions. Chart 5371's listed link returned 404 and has no verified extent.
constexpr Footprint footprints[] = {
    {"111", {-81.2500000, -4.0000000, -80.2833332, -3.3333332}, 100000},
    {"112", {-81.6166667, -4.8500000, -80.9500000, -3.8833333}, 100000},
    {"126", {-80.0333334, -8.1333334, -79.0666636, -7.4666640}, 100000},
    {"1112", {-80.5000000, -3.5166667, -80.2750000, -3.3666666}, 25000},
    {"1121", {-81.0333334, -4.0066667, -80.9599999, -3.9516666}, 10000},
    {"1122", {-81.1000001, -4.1200000, -81.0266666, -4.0666666}, 10000},
    {"1124", {-81.3666667, -4.3283334, -81.1833328, -4.2000006}, 20000},
    {"2231", {-77.2933333, -11.8066667, -77.1600000, -11.7066666}, 15000},
    {"2235", {-77.2666667, -12.0866667, -77.1166666, -11.9866666}, 15000},
    {"2239", {-76.9833334, -12.2966667, -76.8999999, -12.2383330}, 10000},
    {"4101", {-73.5733334, -4.5516667, -73.3133335, -4.3749977}, 75000},
    {"4101", {-72.4541667, -3.6283334, -72.1947249, -3.4513891}, 75000},
    {"4101", {-72.2116667, -3.5652778, -71.9522222, -3.3883336}, 75000},
    {"4101", {-72.0816667, -3.4550000, -71.8216697, -3.2797239}, 75000},
    {"4101", {-71.8538889, -3.4708334, -71.5936133, -3.2955572}, 75000},
    {"4101", {-71.8244445, -3.6219445, -71.5638866, -3.4463856}, 75000},
    {"4101", {-71.7847223, -3.7702778, -71.5244435, -3.5950014}, 75000},
    {"4101", {-71.6500000, -3.9166667, -71.3894436, -3.7413902}, 75000},
    {"4101", {-71.4097223, -3.9544445, -71.1491678, -3.7788923}, 75000},
    {"4101", {-71.2538889, -4.1033334, -70.9936096, -3.9277811}, 75000},
    {"4101", {-71.0144445, -4.0461112, -70.7538885, -3.8705589}, 75000},
    {"4101", {-73.5197223, -4.3927778, -73.2597235, -4.2161089}, 75000},
    {"4101", {-70.7775000, -3.9794445, -70.5169446, -3.8036096}, 75000},
    {"4101", {-70.5366667, -3.9427778, -70.2761090, -3.7669430}, 75000},
    {"4101", {-70.2969445, -3.9555556, -70.0366641, -3.7797208}, 75000},
    {"4101", {-70.2480556, -4.1122223, -69.9874989, -3.9363874}, 75000},
    {"4101", {-70.1263889, -4.2691667, -69.8658352, -4.0933318}, 75000},
    {"4101", {-70.0566667, -4.4302778, -69.7961125, -4.2541672}, 75000},
    {"4101", {-73.3939681, -4.2350000, -73.1331993, -4.0580554}, 75000},
    {"4101", {-73.3119445, -4.0822223, -73.0519465, -3.9052777}, 75000},
    {"4101", {-73.3227778, -3.9244445, -73.0630560, -3.7475000}, 75000},
    {"4101", {-73.3069445, -3.7669445, -73.0472223, -3.5902758}, 75000},
    {"4101", {-73.1852778, -3.6052778, -72.9255614, -3.4283336}, 75000},
    {"4101", {-72.9408334, -3.5722223, -72.6811126, -3.3952781}, 75000},
    {"4101", {-72.6977778, -3.5813889, -72.4383356, -3.4044447}, 75000},
    {"4151", {-73.2730556, -3.7866667, -73.1216659, -3.5833333}, 25000},
    {"5231", {-76.1655531, -5.9210159, -76.0610843, -5.8064510}, 15000},
};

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

ProviderCell makePeruRasterCell(std::string_view number) {
    ProviderCell cell;
    cell.cell = number;
    cell.provider = ChartProvider::peru;
    cell.producer = ChartProducer::peru;
    cell.packageId = cell.cell;
    cell.packageUrl = std::string(downloadPrefix) + cell.cell + ".rar";
    cell.packageVersion = cell.packageUrl;
    for (const auto& footprint : footprints) {
        if (footprint.number != number) continue;
        cell.coverage.push_back(footprint.bounds);
        cell.compilationScale = footprint.scale;
    }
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
    auto cell = makePeruRasterCell(number);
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

} // namespace

const std::vector<ProviderCell>& peruRasterSheets() {
    static const auto sheets = [] {
        std::vector<ProviderCell> cells;
        std::set<std::string_view> seen;
        for (const auto& footprint : footprints) {
            if (seen.insert(footprint.number).second) cells.push_back(makePeruRasterCell(footprint.number));
        }
        return cells;
    }();
    return sheets;
}

bool peruRasterCoverageIntersects(Bounds view) {
    return std::ranges::any_of(footprints, [&](const auto& entry) {
        return providerCoverageIntersects(entry.bounds, view);
    });
}

std::vector<ProviderCell> cachedPeruRasterPackages(const std::filesystem::path& cache, std::stop_token stop) {
    std::vector<ProviderCell> cells;
    for (const auto& cell : peruRasterSheets()) {
        if (stop.stop_requested()) invalid("cache discovery canceled");
        std::error_code ignored;
        if (std::filesystem::is_regular_file(providerPackagePath(cache, cell), ignored)) {
            cells.push_back(cell);
        }
    }
    return cells;
}

std::vector<ProviderCell> readPeruRasterCatalogue(const std::filesystem::path& path, std::stop_token stop) {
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

    const std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> document(
        htmlReadMemory(bytes.data(), static_cast<int>(bytes.size()), nullptr, "UTF-8",
                       HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING | HTML_PARSE_COMPACT),
        &xmlFreeDoc);
    if (!document) invalid("cannot parse catalogue HTML");
    const std::unique_ptr<xmlXPathContext, decltype(&xmlXPathFreeContext)> context(
        xmlXPathNewContext(document.get()), &xmlXPathFreeContext);
    if (!context) invalid("cannot read catalogue table");
    const std::unique_ptr<xmlXPathObject, decltype(&xmlXPathFreeObject)> table(
        xmlXPathEvalExpression(BAD_CAST "//table[thead/tr/th[1][normalize-space(.)='NRO. DE CARTA']"
                                        " and thead/tr/th[2][normalize-space(.)='NOMBRE DE LA CARTA']]/tbody",
                               context.get()),
        &xmlXPathFreeObject);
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
        if (!cell.coverage.empty()) cells.push_back(std::move(cell));
    }
    if (cells.empty()) invalid("no charts with verified coverage");
    return cells;
}

} // namespace chart
