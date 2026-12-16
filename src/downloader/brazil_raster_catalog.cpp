/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/brazil_raster_catalog.hpp"
#include "downloader/catalogue_xml.hpp"

#include <libxml/HTMLparser.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <set>

namespace chart {
namespace {

constexpr std::string_view origin = "https://www.marinha.mil.br";
constexpr std::string_view assetOrigin = "https://assets.marinha.mil.br";
constexpr std::string_view rasterPath = "/chm/sites/www.marinha.mil.br.chm/files/raster/";
constexpr std::size_t maxRows = 2048;
constexpr std::size_t maxFieldBytes = 2048;

struct Footprint {
    std::string_view cell;
    Bounds bounds;
    std::uint32_t scale;
};

constexpr Footprint footprints[] = {
#include "brazil_raster_coverage.inc"
};

constexpr Footprint snapshotFootprints[] = {
#include "raster/brazil_snapshot_coverage.inc"
};

[[noreturn]] void invalid(std::string_view reason) {
    throw std::runtime_error("Brazil raster catalogue: " + std::string(reason));
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string htmlValue(xmlChar* value) {
    const std::unique_ptr<xmlChar, decltype(xmlFree)> guard(value, xmlFree);
    const auto text = trim(catalogueXmlString(value));
    if (text.size() > maxFieldBytes) invalid("overlong field");
    return std::string(text);
}

bool isElement(const xmlNode* node, std::string_view tag) {
    return node->type == XML_ELEMENT_NODE && catalogueXmlString(node->name) == tag;
}

bool hasClass(std::string_view classes, std::string_view key) {
    while (!(classes = trim(classes)).empty()) {
        const auto delimiter = classes.find_first_of(" \t\r\n");
        if (classes.substr(0, delimiter) == key) return true;
        if (delimiter == classes.npos) break;
        classes.remove_prefix(delimiter + 1);
    }
    return false;
}

std::string chartId(std::string_view number) {
    const auto suffix = number.find(" (INT");
    if (suffix != number.npos && number.ends_with(')')) number = number.substr(0, suffix);
    if (number.empty() || number.size() > 32 || number.find_first_not_of(
            "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-") != number.npos) {
        invalid("invalid chart number");
    }
    std::string id(number);
    for (char& character : id) if (character >= 'a' && character <= 'z') character -= 'a' - 'A';
    return id;
}

std::string fileDate(std::string_view date) {
    if (date.empty() || date == "-") return {};
    if (date.size() != 10 || date[2] != '/' || date[5] != '/') invalid("invalid archive date");
    const auto number = [](std::string_view value) {
        unsigned result{};
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, result);
        if (parsed.ec != std::errc{} || parsed.ptr != end) invalid("invalid archive date");
        return result;
    };
    const auto day = std::chrono::day{number(date.substr(0, 2))};
    const auto month = std::chrono::month{number(date.substr(3, 2))};
    const auto year = std::chrono::year{static_cast<int>(number(date.substr(6)))};
    if (!std::chrono::year_month_day{year, month, day}.ok()) invalid("invalid archive date");
    return std::string(date.substr(6)) + '-' + std::string(date.substr(3, 2)) + '-' +
        std::string(date.substr(0, 2));
}

std::pair<std::string, std::string> archiveLink(std::string_view href) {
    auto path = href;
    if (path.starts_with(origin)) path.remove_prefix(origin.size());
    else if (path.starts_with(assetOrigin)) path.remove_prefix(assetOrigin.size());
    if (!path.starts_with(rasterPath)) invalid("unexpected archive location");
    const auto name = path.substr(rasterPath.size());
    if (!name.ends_with(".zip") || name.size() <= 4 || name.size() > 100 ||
        name.substr(0, name.size() - 4).find_first_not_of(
            "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-") != name.npos) {
        invalid("unsafe archive name");
    }
    return {href == path ? std::string(origin) + std::string(path) : std::string(href), std::string(name)};
}

std::uint64_t archiveSize(const xmlNode* field) {
    for (auto* child = field->children; child; child = child->next) {
        if (!isElement(child, "span")) continue;
        const auto content = htmlValue(xmlNodeGetContent(child));
        if (!content.starts_with('(') || !content.ends_with(')')) continue;
        const auto text = std::string_view(content).substr(1, content.size() - 2);
        const auto split = text.find(' ');
        if (split == text.npos) continue;
        const auto unit = text.substr(split + 1);
        const double bytes = unit == "KB" ? 1024.0 : unit == "MB" ? 1048576.0 : 0.0;
        double count{};
        const auto parsed = std::from_chars(text.data(), text.data() + split, count);
        if (parsed.ec == std::errc{} && parsed.ptr == text.data() + split && count >= 0 && count <= 1024) {
            return static_cast<std::uint64_t>(count * bytes);
        }
    }
    return 0;
}

const xmlNode* nextNode(const xmlNode* node, const xmlNode* subtree) {
    if (node->children) return node->children;
    for (auto* parent = node; parent && parent != subtree; parent = parent->parent) {
        if (parent->next) return parent->next;
    }
    return nullptr;
}

std::string archiveHref(const xmlNode* field) {
    std::string result;
    for (const auto* node = field->children; node; node = nextNode(node, field)) {
        if (!isElement(node, "a")) continue;
        if (!result.empty()) invalid("duplicate chart archive link");
        result = htmlValue(xmlGetProp(node, BAD_CAST "href"));
        if (result.empty()) invalid("empty chart archive link");
    }
    return result;
}

std::optional<ProviderCell> readRow(const xmlNode* row) {
    constexpr auto numberClass = "views-field-field-numero-raster";
    constexpr auto titleClass = "views-field-title";
    constexpr auto archiveClass = "views-field-field-carta-raster";
    constexpr auto dateClass = "views-field-field-data-do-arquivo";
    constexpr auto noticeClass = "views-field-field-aviso";
    std::string number, title, date, notice;
    const xmlNode* archive = nullptr;
    for (auto* field = row->children; field; field = field->next) {
        if (!isElement(field, "td")) continue;
        const auto classes = htmlValue(xmlGetProp(field, BAD_CAST "class"));
        if (hasClass(classes, numberClass)) number = htmlValue(xmlNodeGetContent(field));
        if (hasClass(classes, titleClass)) title = htmlValue(xmlNodeGetContent(field));
        if (hasClass(classes, archiveClass)) archive = field;
        if (hasClass(classes, dateClass)) date = htmlValue(xmlNodeGetContent(field));
        if (hasClass(classes, noticeClass)) notice = htmlValue(xmlNodeGetContent(field));
    }
    if (!archive) return {};
    const auto href = archiveHref(archive);
    if (href.empty()) return {}; // CHM marks unavailable charts “Em Elaboração”.
    if (title.empty()) invalid("chart is missing its title");
    auto [url, filename] = archiveLink(href);
    ProviderCell cell;
    cell.provider = ChartProvider::brasil;
    cell.cell = chartId(number);
    cell.packageId = cell.cell;
    cell.title = std::move(title);
    cell.producer = ChartProducer::brazil;
    cell.issueDate = fileDate(date);
    if (notice != "-") cell.update = std::move(notice);
    cell.packageUrl = std::move(url);
    cell.packageVersion = filename + '|' + cell.issueDate + '|' + cell.update;
    cell.packageBytes = archiveSize(archive);
    const auto footprint = std::ranges::lower_bound(footprints, cell.cell, {}, &Footprint::cell);
    if (footprint != std::end(footprints) && footprint->cell == cell.cell) {
        cell.coverage.push_back(footprint->bounds);
        cell.compilationScale = footprint->scale;
    }
    return cell;
}

} // namespace

bool brazilRasterCoverageIntersects(Bounds view) {
    const auto intersects = [&](const auto& entry) {
        return providerCoverageIntersects(entry.bounds, view);
    };
    return std::ranges::any_of(footprints, intersects) || std::ranges::any_of(snapshotFootprints, intersects);
}

bool brazilRasterSnapshotHasSheet(std::string_view cell) {
    return std::ranges::binary_search(snapshotFootprints, cell, {}, &Footprint::cell);
}

void addBrazilRasterSnapshotCoverage(ProviderCatalogue& catalogue) {
    for (auto first = std::begin(snapshotFootprints); first != std::end(snapshotFootprints);) {
        const auto last = std::ranges::upper_bound(first, std::end(snapshotFootprints), first->cell, {}, &Footprint::cell);
        const auto id = "brasil:" + std::string(first->cell);
        const auto [entry, inserted] = catalogue.try_emplace(id);
        auto& cell = entry->second;
        if (inserted) {
            cell.provider = ChartProvider::brasil;
            cell.cell = first->cell;
            cell.packageId = cell.cell;
            cell.producer = ChartProducer::brazil;
            cell.snapshotOnly = true;
        }
        if (cell.coverage.empty()) {
            for (auto footprint = first; footprint != last; ++footprint) {
                cell.coverage.push_back(footprint->bounds);
                cell.compilationScale = std::max(cell.compilationScale, footprint->scale);
            }
        }
        first = last;
    }
}

std::vector<ProviderCell> readBrazilRasterCatalogue(const std::filesystem::path& path, std::stop_token stop) {
    if (stop.stop_requested()) invalid("catalogue read canceled");
    const auto size = std::filesystem::file_size(path);
    if (size == 0 || size > brazilRasterCatalogueBytes) invalid("invalid catalogue size");
    std::ifstream input(path, std::ios::binary);
    std::string html(static_cast<std::size_t>(size), '\0');
    if (!input.read(html.data(), static_cast<std::streamsize>(size)) || input.peek() != std::char_traits<char>::eof() ||
        !trim(html).ends_with("</html>")) {
        invalid("incomplete HTML document");
    }
    const std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> document(htmlReadMemory(
        html.data(), static_cast<int>(html.size()), nullptr, "UTF-8",
        HTML_PARSE_NONET | HTML_PARSE_COMPACT | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING), xmlFreeDoc);
    if (!document) invalid("cannot parse HTML document");
    const auto* root = xmlDocGetRootElement(document.get());
    if (!root || !isElement(root, "html")) invalid("expected HTML catalogue");

    std::vector<ProviderCell> cells;
    std::set<std::string> seen;
    std::size_t rows{};
    for (auto* node = root; node; node = nextNode(node, root)) {
        if (stop.stop_requested()) invalid("catalogue read canceled");
        if (isElement(node, "a")) {
            const auto rel = htmlValue(xmlGetProp(node, BAD_CAST "rel"));
            if (rel == "next") invalid("incomplete paginated catalogue");
        }
        if (!isElement(node, "tr")) continue;
        if (++rows > maxRows) invalid("entry limit exceeded");
        if (auto cell = readRow(node)) {
            if (!seen.insert(cell->cell).second) invalid("duplicate chart number");
            cells.push_back(std::move(*cell));
        }
    }
    if (cells.empty()) invalid("no downloadable BSB/KAP charts");
    return cells;
}

} // namespace chart
