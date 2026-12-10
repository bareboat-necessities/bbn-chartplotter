/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/elwis_catalog.hpp"
#include "downloader/catalogue_xml.hpp"

#include <charconv>
#include <chrono>
#include <set>

namespace chart {
namespace {

constexpr std::string_view atomNamespace = "http://www.w3.org/2005/Atom";
constexpr std::string_view downloadPrefix = "https://www.elwis.de/DE/dynamisch/IENC/File:";
constexpr std::size_t maxPackages = 256;
constexpr std::size_t maxFieldBytes = 2048;

struct Footprint {
    std::string_view version;
    std::string_view cell;
    Bounds bounds;
    std::uint32_t edition;
    std::uint32_t usage;
    std::uint32_t scale;
    std::string_view issueDate;
    std::uint32_t packageBytes;
    std::uint16_t producerCode;
};

constexpr Footprint footprints[] = {
#include "elwis_coverage.inc"
};

[[noreturn]] void invalid(std::string_view message) {
    throw std::runtime_error("ELWIS catalogue: " + std::string(message));
}

bool isDigit(char ch) {
    return ch >= '0' && ch <= '9';
}

bool isHex(char ch) {
    return isDigit(ch) || (ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f');
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \r\n\t");
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1);
}

std::string attribute(xmlTextReaderPtr reader, const char* name) {
    auto* value = xmlTextReaderGetAttribute(reader, reinterpret_cast<const xmlChar*>(name));
    const std::unique_ptr<xmlChar, decltype(xmlFree)> guard(value, xmlFree);
    const auto result = catalogueXmlString(value);
    if (result.size() > maxFieldBytes) invalid("overlong link attribute");
    return std::string(result);
}

std::string pathUrl(std::string_view url) {
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string result(downloadPrefix);
    for (std::size_t at = downloadPrefix.size(); at < url.size(); ++at) {
        const auto ch = static_cast<unsigned char>(url[at]);
        if (ch == '%') {
            if (url.size() - at < 3 || !isHex(url[at + 1]) || !isHex(url[at + 2])) {
                invalid("malformed percent escape in package link");
            }
            result.append(url.substr(at, 3));
            at += 2;
        } else if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || isDigit(ch) ||
                   ch == '-' || ch == '.' || ch == '_' || ch == '~' || ch == ':') {
            result.push_back(static_cast<char>(ch));
        } else {
            result.push_back('%');
            result.push_back(hex[ch >> 4]);
            result.push_back(hex[ch & 0x0f]);
        }
    }
    return result;
}

unsigned parseNumber(std::string_view value) {
    unsigned number{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        invalid("invalid waterway package version");
    }
    return number;
}

std::string_view packageId(std::string_view version) {
    const auto dateAt = version.find('_');
    const auto id = version.substr(0, dateAt);
    if (!id.starts_with("WW") || id.size() < 3 || dateAt == version.npos || version.size() - dateAt < 15) {
        invalid("unrecognized waterway package identifier");
    }
    parseNumber(id.substr(2));
    const auto date = version.substr(dateAt + 1, 10);
    if (date[4] != '-' || date[7] != '-' || version[dateAt + 11] != '_') {
        invalid("invalid waterway package date");
    }
    const auto year = std::chrono::year{static_cast<int>(parseNumber(date.substr(0, 4)))};
    const auto month = std::chrono::month{parseNumber(date.substr(5, 2))};
    const auto day = std::chrono::day{parseNumber(date.substr(8, 2))};
    if (!std::chrono::year_month_day{year, month, day}.ok()) invalid("invalid waterway package date");
    const auto extent = version.substr(dateAt + 12);
    const auto separator = extent.find('_');
    if (separator == extent.npos || parseNumber(extent.substr(0, separator)) >
            parseNumber(extent.substr(separator + 1))) {
        invalid("invalid waterway package chainage");
    }
    return id;
}

struct Entry {
    std::string id, title, link;
    std::string* field{};
    bool open{};
};

std::string_view producerName(std::uint16_t agency) {
    // IHO S-62 producer codes verified against the base-cell DSID_AGEN.
    switch (agency) {
        case 180: return "Bundesamt für Seeschifffahrt und Hydrographie";
        case 40865: return "Hamburg Port Authority";
        case 7984: return elwisProducer;
    }
    return "Unknown chart producer";
}

ElwisPackage finishEntry(const Entry& entry) {
    const auto id = trim(entry.id);
    const auto title = trim(entry.title);
    if (!id.starts_with(downloadPrefix) || !id.ends_with(".zip") || title.empty() || entry.link.empty()) {
        invalid("incomplete waterway package entry");
    }
    const auto version = id.substr(downloadPrefix.size(), id.size() - downloadPrefix.size() - 4);
    const auto linkPath = std::string_view(entry.link).substr(downloadPrefix.size());
    if (!linkPath.starts_with(version) || linkPath.size() <= version.size() + 1 ||
        linkPath[version.size()] != ':') {
        invalid("waterway package link does not match its Atom identifier");
    }
    return {std::string(packageId(version)), std::string(version), std::string(title), pathUrl(entry.link)};
}

} // namespace

bool elwisCoverageIntersects(Bounds view) {
    return std::ranges::any_of(footprints, [&](const auto& entry) {
        return providerCoverageIntersects(entry.bounds, view);
    });
}

std::vector<ElwisPackage> readElwisPackages(const std::filesystem::path& path, std::stop_token stop) {
    bool rootSeen{};
    Entry entry;
    std::vector<ElwisPackage> packages;
    std::set<std::string> uniqueIds;
    readCatalogueXml(path, "ELWIS catalogue", elwisCatalogueBytes, 16, stop,
        [&](xmlTextReaderPtr reader, int type, int depth) {
            const auto name = catalogueXmlString(xmlTextReaderConstLocalName(reader));
            const bool atom = catalogueXmlString(xmlTextReaderConstNamespaceUri(reader)) == atomNamespace;
            if (type == XML_READER_TYPE_ELEMENT) {
                if (depth == 0) {
                    if (!atom || name != "feed") invalid("expected Atom feed");
                    rootSeen = true;
                } else if (depth == 1 && atom && name == "entry") {
                    if (packages.size() >= maxPackages) invalid("waterway count limit exceeded");
                    if (xmlTextReaderIsEmptyElement(reader)) invalid("empty waterway package entry");
                    entry = {};
                    entry.open = true;
                } else if (depth == 1 && atom && name == "link" && attribute(reader, "rel") == "next") {
                    invalid("paginated feed is unsupported");
                } else if (depth == 2 && entry.open && atom) {
                    if (name == "id" || name == "title") {
                        entry.field = name == "id" ? &entry.id : &entry.title;
                        if (!entry.field->empty()) invalid("duplicate waterway package field");
                        if (xmlTextReaderIsEmptyElement(reader)) invalid("empty waterway package field");
                    } else if (name == "link") {
                        auto href = attribute(reader, "href");
                        if (href.starts_with(downloadPrefix)) {
                            if (!entry.link.empty()) invalid("duplicate waterway package link");
                            entry.link = std::move(href);
                        }
                    }
                } else if (entry.field) {
                    invalid("unexpected nested waterway package field");
                }
            } else if (entry.field && (type == XML_READER_TYPE_TEXT || type == XML_READER_TYPE_CDATA ||
                                       type == XML_READER_TYPE_SIGNIFICANT_WHITESPACE)) {
                const auto value = catalogueXmlString(xmlTextReaderConstValue(reader));
                if (value.size() > maxFieldBytes - entry.field->size()) invalid("overlong waterway package field");
                entry.field->append(value);
            } else if (type == XML_READER_TYPE_END_ELEMENT && atom) {
                if (depth == 2) entry.field = nullptr;
                if (depth == 1 && entry.open && name == "entry") {
                    auto package = finishEntry(entry);
                    if (!uniqueIds.insert(package.id).second) invalid("duplicate waterway package");
                    packages.push_back(std::move(package));
                    entry.open = false;
                }
            }
        });
    if (!rootSeen || packages.empty()) invalid("empty Atom catalogue");
    return packages;
}

std::vector<ProviderCell> readElwisCatalogue(const std::filesystem::path& path, std::stop_token stop) {
    std::vector<ProviderCell> cells;
    std::set<std::string_view> uniqueCells;
    for (const auto& package : readElwisPackages(path, stop)) {
        if (stop.stop_requested()) invalid("catalog read canceled");
        for (const auto& seed : footprints) {
            if (!seed.version.starts_with(package.id) || seed.version[package.id.size()] != '_') continue;
            if (!uniqueCells.insert(seed.cell).second) invalid("cell belongs to more than one waterway");
            ProviderCell cell;
            cell.provider = ChartProvider::elwis;
            cell.cell = seed.cell;
            cell.title = package.title;
            cell.producer = producerName(seed.producerCode);
            cell.packageId = package.id;
            cell.packageVersion = package.version;
            cell.packageUrl = package.url;
            cell.coverage = {seed.bounds};
            cell.compilationScale = seed.scale;
            cell.usage = seed.usage;
            if (seed.version == package.version) {
                cell.edition = std::to_string(seed.edition);
                cell.update = "0";
                cell.issueDate = seed.issueDate;
                cell.packageBytes = seed.packageBytes;
            }
            cells.push_back(std::move(cell));
        }
    }
    if (cells.empty()) invalid("no matching waterway footprints");
    return cells;
}

} // namespace chart
