/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/usace_catalog.hpp"
#include "downloader/catalogue_xml.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <optional>
#include <set>
#include <stdexcept>

namespace chart {
namespace {

constexpr std::string_view catalogRoot = "IENCU37ProductCatalog";
constexpr std::string_view distributionOrigin = "https://ienccloud.us/";
constexpr std::size_t maxCells = 4096;
constexpr std::size_t maxFieldBytes = 1024;
constexpr int maxDepth = 8;

[[noreturn]] void invalid(std::string_view reason) {
    throw std::runtime_error("Invalid USACE Inland ENC catalog: " + std::string(reason));
}

std::string_view trim(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

template<class Number>
std::optional<Number> number(std::string_view text) {
    if (text.empty()) return std::nullopt;
    Number value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

std::string postedDate(std::string_view text) {
    if (text.size() != 10 || text[2] != '/' || text[5] != '/') invalid("invalid package date");
    const auto month = number<unsigned>(text.substr(0, 2)).value_or(0);
    const auto day = number<unsigned>(text.substr(3, 2)).value_or(0);
    const auto year = number<unsigned>(text.substr(6, 4)).value_or(0);
    const auto date = std::chrono::year(year) / month / day;
    if (year == 0 || !date.ok()) invalid("invalid package date");
    return std::string(text.substr(6, 4)) + '-' + std::string(text.substr(0, 2)) + '-' +
           std::string(text.substr(3, 2));
}

bool validTime(std::string_view text) {
    return text.size() == 5 && text[2] == ':' &&
           number<unsigned>(text.substr(0, 2)).value_or(24) < 24 &&
           number<unsigned>(text.substr(3, 2)).value_or(60) < 60;
}

bool validCell(std::string_view name) {
    return name.size() == 8 && name.starts_with("U37") &&
           std::ranges::all_of(name.substr(3, 2), [](char letter) { return letter >= 'A' && letter <= 'Z'; }) &&
           std::ranges::all_of(name.substr(5), [](char digit) { return digit >= '0' && digit <= '9'; });
}

bool validPackage(std::string_view url, const std::string& cell) {
    if (!url.starts_with(distributionOrigin) || !url.ends_with('/' + cell + ".zip")) return false;
    url.remove_prefix(distributionOrigin.size());
    return !url.empty() && url.front() != '/' && url.find("..") == std::string_view::npos &&
           std::ranges::all_of(url, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '.';
           });
}

// Publisher size is approximate and can describe unpacked rather than HTTP bytes.
std::uint64_t advertisedBytes(std::string_view text) {
    constexpr std::array<std::pair<std::string_view, double>, 3> units{{
        {" MB", 1'000'000}, {" KB", 1'000}, {" B", 1},
    }};
    for (const auto& [suffix, multiplier] : units) {
        if (!text.ends_with(suffix)) continue;
        const auto amount = number<double>(trim(text.substr(0, text.size() - suffix.size())));
        if (amount && std::isfinite(*amount) && *amount > 0 && *amount <= 10'000'000'000.0 / multiplier) {
            return static_cast<std::uint64_t>(*amount * multiplier + 0.5);
        }
    }
    return 0;
}

enum Field : std::size_t {
    name, edition, river, from, to, west, south, east, north, url, date, time, size, fieldCount,
};

using Fields = std::array<std::optional<std::string>, fieldCount>;

std::optional<Field> fieldName(std::string_view group, std::string_view key) {
    if (group == "Cell") {
        if (key == "name") return name;
        if (key == "edition") return edition;
        if (key == "river_name") return river;
    } else if (group == "location") {
        if (key == "from") return from;
        if (key == "to") return to;
    } else if (group == "area") {
        if (key == "west") return west;
        if (key == "south") return south;
        if (key == "east") return east;
        if (key == "north") return north;
    } else if (group == "s57_file") {
        if (key == "location") return url;
        if (key == "date_posted") return date;
        if (key == "time_posted") return time;
        if (key == "file_size") return size;
    }
    return std::nullopt;
}

ProviderCell makeCell(const Fields& fields) {
    const auto value = [&](Field key) { return fields[key] ? trim(*fields[key]) : std::string_view{}; };
    const auto coordinate = [&](Field key, double limit) {
        const auto result = number<double>(value(key));
        if (!result || !std::isfinite(*result) || std::abs(*result) > limit) invalid("invalid cell coordinates");
        return *result;
    };
    ProviderCell cell;
    cell.cell = value(name);
    if (!validCell(cell.cell)) invalid("invalid cell identifier");
    cell.producer = "U.S. Army Corps of Engineers";
    cell.title = value(river);
    const auto start = value(from);
    const auto end = value(to);
    if (!start.empty() && !end.empty()) {
        if (!cell.title.empty()) cell.title += " — ";
        cell.title += std::string(start) + " to " + std::string(end);
    }
    const auto version = value(edition);
    const auto separator = version.find('.');
    if (separator == std::string_view::npos) invalid("missing edition or update");
    const auto major = number<unsigned>(version.substr(0, separator)).value_or(0);
    const auto updateNumber = number<unsigned>(version.substr(separator + 1)).value_or(1000);
    if (major == 0 || updateNumber > 999) invalid("invalid edition or update");
    cell.edition = std::to_string(major);
    cell.update = std::to_string(updateNumber);
    cell.issueDate = postedDate(value(date));
    cell.packageId = cell.cell;
    cell.packageUrl = value(url);
    if (!validPackage(cell.packageUrl, cell.cell)) invalid("unexpected chart package URL");
    cell.packageVersion = cell.edition + '.' + cell.update + '@' + cell.issueDate;
    if (const auto postedTime = value(time); !postedTime.empty()) {
        if (!validTime(postedTime)) invalid("invalid package time");
        cell.packageVersion += 'T';
        cell.packageVersion += postedTime;
    }
    cell.packageBytes = advertisedBytes(value(size));
    Bounds bounds{coordinate(west, 180), coordinate(south, 90), coordinate(east, 180), coordinate(north, 90)};
    if (bounds.west > bounds.east) bounds.east += 360;
    if (bounds.west >= bounds.east || bounds.south >= bounds.north) invalid("empty cell coverage");
    cell.coverage.push_back(bounds);
    // The U37 catalog supplies neither scale nor usage. Read both from the
    // exchange-set headers during installation.
    return cell;
}

} // namespace

std::vector<ProviderCell> readUsaceCatalogue(const std::filesystem::path& path, std::stop_token stop) {
    std::vector<ProviderCell> cells;
    std::set<std::string> identifiers;
    Fields fields;
    std::optional<std::string> catalogVersion;
    std::array<std::string, maxDepth + 1> tags;
    std::string* capture{};
    int captureDepth{-1};
    bool sawHeader{};
    const auto visit = [&](xmlTextReaderPtr reader, int type, int depth) {
        if (type == XML_READER_TYPE_ELEMENT) {
            if (capture) invalid("unexpected nested field");
            const auto tag = catalogueXmlString(xmlTextReaderConstName(reader));
            if (tag.size() > maxFieldBytes) invalid("oversized element name");
            tags[depth] = tag;
            const bool empty = xmlTextReaderIsEmptyElement(reader);
            if (depth == 0 && (tag != catalogRoot || empty)) invalid("unexpected catalog root");
            if (depth == 1) {
                if (tag == "Header" && !sawHeader && cells.empty() && !empty) {
                    sawHeader = true;
                } else if (tag == "Cell" && sawHeader && !empty) {
                    fields = {};
                } else {
                    invalid("unexpected catalog entry");
                }
            }
            if (depth == 2 && tags[1] == "Header" && tag == "ref_spec_vers") {
                if (catalogVersion) invalid("duplicate catalog version");
                if (empty) invalid("empty catalog version");
                capture = &catalogVersion.emplace();
            } else if (tags[1] == "Cell" && (depth == 2 || depth == 3)) {
                if (const auto key = fieldName(tags[depth - 1], tag)) {
                    if (fields[*key]) invalid("duplicate chart field");
                    auto& field = fields[*key].emplace();
                    if (!empty) capture = &field;
                }
            }
            if (capture) captureDepth = depth;
        } else if (type == XML_READER_TYPE_END_ELEMENT) {
            if (capture && depth == captureDepth) capture = nullptr;
            if (depth == 1 && tags[1] == "Cell") {
                if (cells.size() >= maxCells) invalid("entry limit exceeded");
                auto cell = makeCell(fields);
                if (!identifiers.insert(cell.cell).second) invalid("duplicate chart identifier");
                cells.push_back(std::move(cell));
            }
        } else if (capture && (type == XML_READER_TYPE_TEXT || type == XML_READER_TYPE_CDATA ||
                               type == XML_READER_TYPE_WHITESPACE || type == XML_READER_TYPE_SIGNIFICANT_WHITESPACE)) {
            const auto value = catalogueXmlString(xmlTextReaderConstValue(reader));
            if (value.size() > maxFieldBytes - capture->size()) invalid("field size limit exceeded");
            capture->append(value);
        }
    };
    readCatalogueXml(path, "USACE Inland ENC catalog", maxUsaceCatalogueBytes, maxDepth, stop, visit);
    if (cells.empty()) invalid("empty catalog");
    if (!catalogVersion || trim(*catalogVersion) != "1") invalid("unsupported catalog version");
    return cells;
}

} // namespace chart
