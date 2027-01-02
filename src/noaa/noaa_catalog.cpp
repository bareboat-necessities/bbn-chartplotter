/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "noaa/noaa_catalog.hpp"
#include "downloader/chart_provider.hpp"
#include "downloader/osea_catalog.hpp"
#include "charts/chart_plan.hpp"
#include "cache/source_fingerprint.hpp"
#include "charts/pack_inventory.hpp"
#include "core/chart.hpp"
#include "core/navigation.hpp"
#include "downloader/downloads.hpp"
#include "noaa/noaa_cell.hpp"

#include <libxml/xmlreader.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <unordered_set>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr auto oldCatalogFormat = "NOAA-ENC-COVERAGE-1";
constexpr auto catalogFormat = "NOAA-ENC-COVERAGE-2";
constexpr auto catalogCollection = "NOAA provider catalogue";
constexpr std::size_t maxRecords = 100'000;
constexpr std::uintmax_t maxIndexBytes = 64U << 20;
constexpr double radians = 0.017453292519943295;
constexpr double meanEarthRadius = 6'371'008.8;
constexpr double metresPerNauticalMile = 1'852.0;

struct Record {
    std::string cell;
    Bounds coverage;
    CoveragePolygon polygon;
    std::string edition;
    std::string issueDate;
    std::string status;
    unsigned compilationScale{};
    unsigned localBand{}; // On NOAA records the band is in the cell name.
    bool raster{};
    bool symbolReachOnly{};

    [[nodiscard]] unsigned band() const {
        return localBand ? localBand : static_cast<unsigned>(cell[2] - '0');
    }
};

bool withdrawn(std::string_view status) {
    return status == "obsolete" || status == "withdrawn" || status == "cancelled" || status == "canceled";
}

unsigned localBand(const ChartInventoryCell& cell) {
    // Use the provider's published band for OSEA read-ahead. CM93 has its own
    // scales, which do not follow the limits of the usage bands.
    if (cell.provider != ChartProvider::local && cell.provider != ChartProvider::openseamap &&
        cell.provider != ChartProvider::cm93) {
        return cell.compilationScale ? chartBandForScale(cell.compilationScale) : 6;
    }
    return cell.usageBand >= 1 && cell.usageBand <= 6 ? cell.usageBand : chartBandForScale(cell.compilationScale);
}

class TemporaryCatalog {
public:
    explicit TemporaryCatalog(const fs::path& parent) {
        fs::create_directories(parent);
        auto pattern = (parent / ".catalog-XXXXXX").string();
        if (chart::platform::mkdtemp(pattern.data()) == nullptr) {
            throw std::system_error(errno, std::generic_category(), "Create NOAA catalog staging directory");
        }
        directory = std::move(pattern);
    }

    ~TemporaryCatalog() {
        std::error_code ignored;
        fs::remove_all(directory, ignored);
    }

    TemporaryCatalog(const TemporaryCatalog&) = delete;
    TemporaryCatalog& operator=(const TemporaryCatalog&) = delete;

    fs::path directory;
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("NOAA catalog selection canceled");
    }
}

std::string_view trim(std::string_view text) {
    constexpr std::string_view whiteSpace = " \t\r\n";
    const auto first = text.find_first_not_of(whiteSpace);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(whiteSpace) - first + 1);
}

std::optional<double> readNumber(std::string_view& source) {
    source = trim(source);
    if (source.starts_with('+')) {
        source.remove_prefix(1);
    }
    if (source.empty()) {
        return std::nullopt;
    }
    double value{};
    const auto parsed = std::from_chars(source.data(), source.data() + source.size(), value);
    if (parsed.ec != std::errc{} || !std::isfinite(value)) {
        return std::nullopt;
    }
    source.remove_prefix(static_cast<std::size_t>(parsed.ptr - source.data()));
    return value;
}

bool validArea(const NoaaArea& area) {
    return std::isfinite(area.west) && std::isfinite(area.east) &&
           area.west >= -180.0 && area.west <= 180.0 && area.east >= -180.0 && area.east <= 180.0 &&
           area.south >= -90.0 && area.north <= 90.0 && area.south < area.north &&
           area.west != area.east && !(area.west == 180.0 && area.east == -180.0);
}

bool validCoverage(Bounds bounds) {
    return bounds.valid() && bounds.west < bounds.east && bounds.east - bounds.west <= 360.0 &&
           bounds.west >= -360.0 && bounds.east <= 360.0 &&
           bounds.south >= -90.0 && bounds.north <= 90.0 && bounds.south < bounds.north;
}

std::vector<std::uint8_t> fromHex(std::string_view input) {
    if (input == "-") return {};
    if (input.size() % 2 != 0) throw std::runtime_error("Odd-length NOAA coverage polygon");
    std::vector<std::uint8_t> bytes;
    bytes.reserve(input.size() / 2);
    while (!input.empty()) {
        unsigned decoded{};
        const auto parsed = std::from_chars(input.data(), input.data() + 2, decoded, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != input.data() + 2) {
            throw std::runtime_error("Invalid NOAA coverage polygon");
        }
        bytes.push_back(static_cast<std::uint8_t>(decoded));
        input.remove_prefix(2);
    }
    return bytes;
}

void toHex(std::ostream& output, std::span<const std::uint8_t> bytes) {
    if (bytes.empty()) {
        output << '-';
        return;
    }
    constexpr std::string_view digits = "0123456789abcdef";
    for (const auto byte : bytes) output << digits[byte >> 4] << digits[byte & 0xf];
}

std::vector<Record> readIndex(const fs::path& path, std::stop_token stop) {
    if (fs::file_size(path) > maxIndexBytes) {
        throw std::runtime_error("Cached NOAA ENC catalog exceeds the size limit");
    }
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    std::string format;
    std::size_t count{};
    if (!(input >> format >> count) || (format != catalogFormat && format != oldCatalogFormat) ||
        count == 0 || count > maxRecords) {
        throw std::runtime_error("Cannot read the cached NOAA ENC catalog");
    }
    std::vector<Record> records;
    records.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        checkStop(stop);
        Record record;
        auto& bounds = record.coverage;
        if (!(input >> record.cell >> bounds.west >> bounds.south >> bounds.east >> bounds.north) ||
            !validCoverage(bounds) || normalizeNoaaCell(record.cell) != record.cell) {
            throw std::runtime_error("Invalid coverage in the cached NOAA ENC catalog");
        }
        if (format == catalogFormat) {
            std::string hex;
            bool exclusion{};
            if (!(input >> std::quoted(record.edition) >> std::quoted(record.issueDate) >> std::quoted(record.status) >>
                  record.compilationScale >> exclusion >> hex)) {
                throw std::runtime_error("Invalid geometry metadata in the cached NOAA ENC catalog");
            }
            record.polygon = {bounds, fromHex(hex), exclusion};
        }
        records.push_back(std::move(record));
    }
    if (input >> format || input.bad()) {
        throw std::runtime_error("Invalid data after coverage in the cached NOAA ENC catalog");
    }
    return records;
}

void writeIndex(const fs::path& path, const std::vector<Record>& records, std::stop_token stop) {
    std::ofstream output(path);
    output.imbue(std::locale::classic());
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << catalogFormat << ' ' << records.size() << '\n' << std::setprecision(
        std::numeric_limits<double>::max_digits10);
    for (const auto& record : records) {
        checkStop(stop);
        const auto& bounds = record.coverage;
        output << record.cell << ' ' << bounds.west << ' ' << bounds.south << ' ' << bounds.east << ' ' << bounds.north
               << ' ' << std::quoted(record.edition) << ' ' << std::quoted(record.issueDate) << ' '
               << std::quoted(record.status) << ' ' << record.compilationScale << ' ' << record.polygon.exclusion << ' ';
        toHex(output, record.polygon.wkb);
        output << '\n';
    }
    output.close();
}

struct XmlTextDeleter {
    void operator()(xmlChar* value) const { xmlFree(value); }
};

using XmlText = std::unique_ptr<xmlChar, XmlTextDeleter>;

std::string_view xmlName(xmlTextReaderPtr reader) {
    const auto* name = xmlTextReaderConstLocalName(reader);
    return name ? std::string_view(reinterpret_cast<const char*>(name)) : std::string_view{};
}

std::string_view xmlValue(const XmlText& text) {
    return text ? trim(reinterpret_cast<const char*>(text.get())) : std::string_view{};
}

class CatalogReader {
public:
    std::vector<Record> read(const fs::path& input, std::stop_token stop) {
        const std::unique_ptr<xmlTextReader, decltype(&xmlFreeTextReader)> reader(
            xmlReaderForFile(chart::platform::narrow(input).c_str(), nullptr,
                             XML_PARSE_NONET | XML_PARSE_COMPACT | XML_PARSE_NOERROR | XML_PARSE_NOWARNING),
            xmlFreeTextReader);
        if (!reader) {
            throw std::runtime_error("Cannot open the downloaded NOAA ENC product catalog");
        }
        int status{};
        while ((status = xmlTextReaderRead(reader.get())) == 1) {
            checkStop(stop);
            const int type = xmlTextReaderNodeType(reader.get());
            if (type == XML_READER_TYPE_ELEMENT) {
                start(reader.get());
            } else if (type == XML_READER_TYPE_END_ELEMENT) {
                end(xmlTextReaderDepth(reader.get()));
            } else if (type == XML_READER_TYPE_DOCUMENT_TYPE) {
                throw std::runtime_error("Unexpected document type in the NOAA ENC product catalog");
            }
        }
        if (status < 0 || records_.empty()) {
            throw std::runtime_error("No valid chart coverage in the downloaded NOAA ENC product catalog");
        }
        return std::move(records_);
    }

private:
    void start(xmlTextReaderPtr reader) {
        const int depth = xmlTextReaderDepth(reader);
        const auto name = xmlName(reader);
        if (name == "MD_DataIdentification" && !xmlTextReaderIsEmptyElement(reader)) {
            identification_ = depth;
            firstRecord_ = records_.size();
        } else if (identification_ >= 0 && depth == identification_ + 3 && name == "title" &&
                   cell_.empty()) {
            const XmlText value(xmlTextReaderReadString(reader));
            const auto id = xmlValue(value);
            if (id.starts_with("US") && id.size() == 8 && id[2] >= '1' && id[2] <= '6' &&
                id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == std::string_view::npos) {
                cell_ = id;
            }
        } else if (!cell_.empty() && identification_ >= 0) {
            if (name == "edition" || name == "Date" || name == "denominator" || name == "MD_ProgressCode") {
                const XmlText value(xmlTextReaderReadString(reader));
                auto text = xmlValue(value);
                if (name == "edition") edition_ = text;
                if (name == "Date" && text.size() == 10 && text > std::string_view(issueDate_)) issueDate_ = text;
                if (name == "MD_ProgressCode") status_ = text;
                if (name == "denominator") {
                    if (const auto scale = readNumber(text); scale && *scale > 0 && *scale <= std::numeric_limits<unsigned>::max()) {
                        compilationScale_ = static_cast<unsigned>(*scale);
                    }
                }
            }
            readCoverage(reader, name, depth);
        }
    }

    void readCoverage(xmlTextReaderPtr reader, std::string_view name, int depth) {
        if (name == "EX_BoundingPolygon") {
            extent_ = depth;
            exclusion_ = false;
        } else if (extent_ >= 0 && name == "extentTypeCode") {
            const XmlText value(xmlTextReaderReadString(reader));
            const auto type = xmlValue(value);
            exclusion_ = type == "false" || type == "0";
        } else if (extent_ >= 0 && name == "Polygon" && !xmlTextReaderIsEmptyElement(reader)) {
            polygon_ = depth;
            rings_.clear();
        } else if (polygon_ >= 0 && (name == "exterior" || name == "interior") && !xmlTextReaderIsEmptyElement(reader)) {
            ring_ = depth;
            rings_.emplace_back();
        } else if (ring_ >= 0 && (name == "pos" || name == "posList")) {
            const XmlText value(xmlTextReaderReadString(reader));
            auto coordinates = xmlValue(value);
            addCoordinates(coordinates);
        }
    }

    void addCoordinates(std::string_view coordinates) {
        // NOAA emits ISO 19115 geographic GML positions in latitude, longitude order.
        while (!coordinates.empty()) {
            const auto latitude = readNumber(coordinates);
            const auto longitude = readNumber(coordinates);
            if (!latitude || !longitude || std::abs(*latitude) > 90.0 || std::abs(*longitude) > 360.0) {
                throw std::runtime_error("Invalid geographic coordinates in the NOAA ENC product catalog");
            }
            rings_.back().push_back({*longitude, *latitude});
            coordinates = trim(coordinates);
        }
    }

    void end(int depth) {
        if (depth == ring_) {
            ring_ = -1;
        } else if (depth == polygon_) {
            if (records_.size() == maxRecords) throw std::runtime_error("NOAA ENC product catalog exceeds the coverage record limit");
            if (!rings_.empty()) {
                auto polygon = geographicPolygon(rings_.front(), std::span(rings_).subspan(1), exclusion_);
                if (!polygon.wkb.empty() && validCoverage(polygon.envelope)) {
                    const auto envelope = polygon.envelope;
                    records_.push_back({cell_, envelope, std::move(polygon), {}, {}, {}});
                }
            }
            polygon_ = -1;
        } else if (depth == extent_) {
            extent_ = -1;
        } else if (depth == identification_) {
            identification_ = -1;
            for (auto i = firstRecord_; i < records_.size(); ++i) {
                auto& record = records_[i];
                record.edition = edition_;
                record.issueDate = issueDate_;
                record.status = status_;
                record.compilationScale = compilationScale_;
            }
            cell_.clear();
            edition_.clear();
            issueDate_.clear();
            status_.clear();
            compilationScale_ = 0;
        }
    }

    int identification_{-1};
    int extent_{-1};
    int polygon_{-1};
    int ring_{-1};
    std::size_t firstRecord_{};
    bool exclusion_{};
    std::vector<std::vector<Point>> rings_;
    std::string cell_;
    std::string edition_;
    std::string issueDate_;
    std::string status_;
    unsigned compilationScale_{};
    std::vector<Record> records_;
};

std::vector<Record> loadCatalog(const fs::path& directory, bool refresh, bool offline, std::stop_token stop) {
    const auto index = directory / "catalog-v1.txt";
    if ((!refresh || offline) && fs::is_regular_file(index)) {
        try {
            return readIndex(index, stop);
        } catch (const std::exception&) {
            if (offline || stop.stop_requested()) {
                throw;
            }
        }
    }

    if (offline) {
        throw std::runtime_error("NOAA area selection needs a cached catalog in offline mode");
    }

    const TemporaryCatalog staged(directory);
    const auto xml = staged.directory / "catalog.xml";
    // Refresh the index only if NOAA changed the catalog since it was built.
    if (fs::is_regular_file(index) && !downloadNoaaCatalogXml(xml, stop, index)) {
        try {
            return readIndex(index, stop);
        } catch (const std::exception&) {
            if (stop.stop_requested()) throw;
        }
    }
    if (!fs::is_regular_file(xml)) downloadNoaaCatalogXml(xml, stop);
    auto records = CatalogReader{}.read(xml, stop);
    const auto prepared = staged.directory / "catalog.txt";
    writeIndex(prepared, records, stop);
    fs::rename(prepared, index);
    std::error_code error;
    fs::rename(fs::path(xml.string() + ".validator"), fs::path(index.string() + ".validator"), error);
    if (error) fs::remove(fs::path(index.string() + ".validator"), error);
    return records;
}

struct Catalog {
    std::vector<Record> records;
    InventoryStore inventory;
    std::string fingerprint;
};

std::vector<InventoryRevision> inventoryRecords(const std::vector<Record>& records, const fs::path& directory,
                                                std::string_view fingerprint) {
    std::map<std::string, InventoryRevision, std::less<>> cells;
    for (const auto& record : records) {
        auto [item, inserted] = cells.try_emplace(record.cell);
        auto& revision = item->second;
        auto& cell = revision.cell;
        if (inserted) {
            revision.identity = record.cell;
            revision.producer = ChartProducer::noaa;
            revision.standard = InventoryStandard::s57;
            revision.cell.issueDate = record.issueDate;
            revision.statusDetail = record.status;
            revision.providerFingerprint = fingerprint;
            revision.status = withdrawn(record.status) ? InventoryStatus::withdrawn : InventoryStatus::advertised;
            cell.provider = ChartProvider::noaa;
            cell.source = directory / (record.cell + ".zip");
            cell.cell = record.cell;
            cell.edition = record.edition;
            cell.fingerprint = fingerprint;
            cell.compilationScale = record.compilationScale;
            cell.usageBand = static_cast<unsigned>(record.cell[2] - '0');
        }
        if (!record.polygon.exclusion) cell.coverage.push_back(record.coverage);
        if (!record.polygon.wkb.empty()) {
            revision.quality = CoverageQuality::providerPolygon;
            revision.polygons.push_back(record.polygon);
        }
    }
    std::vector<InventoryRevision> result;
    result.reserve(cells.size());
    for (auto& [_, revision] : cells) result.push_back(std::move(revision));
    return result;
}

// Retain the parsed prefetch catalogue in memory. A refresh call rechecks the
// provider even when this process already holds a catalogue snapshot.
std::shared_ptr<const Catalog> openCatalog(const fs::path& directory, bool refresh, bool offline,
                                          std::stop_token stop) {
    struct Loaded {
        std::uintmax_t size{};
        fs::file_time_type modified{};
        std::shared_ptr<const Catalog> catalogue;
    };
    static std::mutex mutex;
    static std::map<fs::path, Loaded> loaded;
    const auto index = directory / "catalog-v1.txt";
    const auto identity = [&]() -> std::optional<std::pair<std::uintmax_t, fs::file_time_type>> {
        std::error_code error;
        const auto size = fs::file_size(index, error);
        if (error) return std::nullopt;
        const auto modified = fs::last_write_time(index, error);
        if (error) return std::nullopt;
        return std::pair{size, modified};
    };
    const bool download = refresh && !offline;
    const std::scoped_lock lock(mutex);
    auto& entry = loaded[index];
    if (const auto current = identity(); entry.catalogue && current &&
        *current == std::pair{entry.size, entry.modified} && !download) {
        return entry.catalogue;
    }
    auto records = loadCatalog(directory, download, offline, stop);
    const auto fingerprint = fingerprintSources({index}, stop, catalogFormat);
    auto catalogue = std::shared_ptr<Catalog>(new Catalog{std::move(records),
        InventoryStore(directory.parent_path() / "chart-inventory.sqlite"), fingerprint});
    catalogue->inventory.refreshCatalogue(catalogCollection, fingerprint, [&] {
        return inventoryRecords(catalogue->records, directory, fingerprint);
    }, stop);
    if (const auto current = identity()) {
        entry = {current->first, current->second, catalogue};
    }
    return catalogue;
}

// Coverage is in degrees.
double coverageScreenDistance(const View& view, Bounds coverage) {
    const auto southwest = mercator(coverage.west, coverage.south);
    const auto northeast = mercator(coverage.east, coverage.north);
    return screenDistance(view, {southwest.x, southwest.y, northeast.x, northeast.y});
}

Bounds areaBounds(const NoaaArea& area) {
    if (!validArea(area)) {
        throw std::invalid_argument("Invalid NOAA chart area");
    }
    return {area.west, area.south, area.east + (area.east < area.west ? 360.0 : 0.0), area.north};
}

std::vector<std::string> cellsForArea(Bounds request, const std::vector<Record>& records, std::stop_token stop) {
    const Point center = request.center();
    const double longitudeScale = std::cos(center.y * radians);

    std::map<std::string, double> distances;
    for (const auto& record : records) {
        checkStop(stop);
        if (record.polygon.exclusion || withdrawn(record.status)) continue;
        const auto& bounds = record.coverage;
        const auto chartCenter = bounds.center();
        const double delta = std::remainder(chartCenter.x - center.x, 360.0);
        const double shift = center.x + delta - chartCenter.x;
        if (bounds.west + shift >= request.east || bounds.east + shift <= request.west ||
            bounds.south >= request.north || bounds.north <= request.south) {
            continue;
        }
        const double distance = std::hypot(delta * longitudeScale, chartCenter.y - center.y);
        const auto [entry, inserted] = distances.try_emplace(record.cell, distance);
        if (!inserted) {
            entry->second = std::min(entry->second, distance);
        }
    }

    std::vector<std::string> cells;
    cells.reserve(distances.size());
    for (const auto& entry : distances) {
        cells.push_back(entry.first);
    }
    std::ranges::sort(cells, [&](const std::string& first, const std::string& second) {
        if (first[2] != second[2]) {
            return first[2] < second[2];
        }
        return std::pair{distances.at(first), std::string_view(first)} <
               std::pair{distances.at(second), std::string_view(second)};
    });
    return cells;
}

Bounds intersection(Bounds first, Bounds second) {
    return {std::max(first.west, second.west), std::max(first.south, second.south),
            std::min(first.east, second.east), std::min(first.north, second.north)};
}

bool hasArea(Bounds bounds) {
    constexpr double edgeTolerance = 1e-9;
    return bounds.east - bounds.west > edgeTolerance && bounds.north - bounds.south > edgeTolerance;
}

// Square degrees of the smallest gap worth a finer chart at this display scale.
double minimumGapArea(const NoaaViewport& viewport, Bounds bounds) {
    if (!viewport.view || !(viewport.view->metersPerPixel > 0)) return 0;
    const double latitude = viewport.center ? viewport.center->second : bounds.center().y;
    const double pixel = viewport.view->metersPerPixel / metersPerDegree;
    // Tilt foreshortens the screen: each pixel spans more ground (1 / determinant).
    const auto basis = viewBasis(*viewport.view);
    const double determinant = std::abs(basis.horizontal.x * basis.vertical.y - basis.horizontal.y * basis.vertical.x);
    return minimumGapPixels * pixel * pixel * std::cos(std::clamp(latitude, -maximumLatitude, maximumLatitude) * radians) /
           std::max(determinant, 1e-3);
}

CoverageSelection visibleCells(const NoaaViewport& viewport, Bounds bounds, const Catalog* catalogue,
                               std::span<const ChartInventoryCell> local, const fs::path& downloadDir,
                               bool offline, std::span<const std::string> unavailable, std::stop_token stop,
                               bool rasterOnly = false, std::span<const InventoryRevision> packed = {}) {
    const Point center = bounds.center();
    const double longitudeScale = std::cos(center.y * radians);
    const auto advertised = catalogue ? catalogue->inventory.candidates(catalogCollection, bounds)
                                      : std::vector<InventoryRevision>{};
    std::optional<InventoryStore> localInventory;
    const auto inventoryPath = downloadDir.parent_path() / "chart-inventory.sqlite";
    if (!catalogue && !local.empty() && fs::is_regular_file(inventoryPath)) localInventory.emplace(inventoryPath);
    const auto installed = catalogue ? catalogue->inventory.candidates("installed", bounds)
        : localInventory ? localInventory->candidates("installed", bounds)
                         : std::vector<InventoryRevision>{};
    std::map<std::string, const InventoryRevision*, std::less<>> installedById;
    for (const auto& revision : installed) {
        installedById.emplace(revision.cell.id(), &revision);
    }
    for (const auto& revision : packed) {
        auto [entry, inserted] = installedById.try_emplace(revision.cell.id(), &revision);
        if (!inserted && !localGenerationAvailable(downloadDir.parent_path(), *entry->second))
            entry->second = &revision;
    }
    std::vector<CoverageCandidate> ordered;
    ordered.reserve(advertised.size() + local.size());
    std::optional<ViewFootprint> orientedFootprint;
    if (viewport.view && viewport.view->rotation != 0 && viewport.logicalSize) {
        orientedFootprint.emplace(*viewport.view, *viewport.logicalSize, chartSymbolMarginPixels);
    }
    const auto add = [&](std::string id, unsigned band, bool available, const ChartInventoryCell& source,
                         const std::vector<CoveragePolygon>& polygons) -> CoverageCandidate* {
        checkStop(stop);
        CoverageCandidate candidate;
        candidate.id = std::move(id);
        candidate.compilationScale = source.compilationScale;
        candidate.band = band;
        candidate.distance = std::numeric_limits<double>::infinity();
        for (const auto box : source.coverage) {
            if (orientedFootprint) {
                const auto lower = mercator(box.west, box.south);
                const auto upper = mercator(box.east, box.north);
                const Bounds projected{lower.x, lower.y, upper.x, upper.y};
                if (std::ranges::none_of(orientedFootprint->shifts(projected), [&](double shift) {
                    return orientedFootprint->intersects(projected, shift);
                })) continue;
            }
            const auto recordCenter = box.center();
            const double delta = std::remainder(recordCenter.x - center.x, 360.0);
            const double nearest = center.x + delta - recordCenter.x;
            for (const auto shift : {nearest, nearest - 360.0, nearest + 360.0}) {
                const auto clipped = intersection(bounds, {box.west + shift, box.south, box.east + shift, box.north});
                if (!hasArea(clipped)) continue;
                const double distance = std::hypot(delta * longitudeScale, recordCenter.y - center.y);
                candidate.distance = std::min(candidate.distance, distance);
                candidate.footprints.push_back(clipped);
            }
        }
        if (candidate.footprints.empty()) return nullptr;
        candidate.polygons = polygons;
        candidate.cell = source.cell;
        candidate.issueDate = source.issueDate;
        candidate.usable = available && std::ranges::find(unavailable, candidate.id) == unavailable.end();
        return &ordered.emplace_back(std::move(candidate));
    };
    for (const auto& record : advertised) {
        if (record.status == InventoryStatus::withdrawn) continue;
        const auto it = installedById.find(record.identity);
        const auto* active = it == installedById.end() ? nullptr : it->second;
        const bool manifestAvailable = offline && active && !active->generationManifest.empty() &&
            fs::is_regular_file(downloadDir.parent_path() / active->generationManifest);
        // An offline copy can be older than the advertised edition. Use its
        // actual coverage when it can be opened through the published manifest.
        const auto* prepared = active && active->quality == CoverageQuality::cellPolygon &&
            (manifestAvailable || active->cell.edition == record.cell.edition) ? active : nullptr;
        auto* candidate = add(record.cell.cell, record.cell.usageBand,
            !offline || manifestAvailable || fs::is_regular_file(downloadDir / (record.cell.cell + ".zip")),
            prepared ? prepared->cell : record.cell, prepared ? prepared->polygons : record.polygons);
        if (candidate && !candidate->compilationScale) candidate->compilationScale = record.cell.compilationScale;
    }
    const std::vector<CoveragePolygon> noPolygons;
    for (const auto& cell : local) {
        if (isRasterProvider(cell.provider) != rasterOnly) continue;
        const auto id = cell.id();
        const auto it = installedById.find(id);
        const auto* active = it == installedById.end() ? nullptr : it->second;
        const bool localCell = cell.provider == ChartProvider::local;
        const bool hasManifest = active && !active->generationManifest.empty() &&
            fs::is_regular_file(downloadDir.parent_path() / active->generationManifest);
        const bool sameVersion = localCell ? active && active->cell.fingerprint == cell.fingerprint
            : active && (cell.edition.empty() || (active->cell.edition == cell.edition && active->cell.update == cell.update));
        const auto* prepared = active && active->quality == CoverageQuality::cellPolygon &&
            !cell.symbolReachOnly && (sameVersion || (offline && hasManifest)) ? active : nullptr;
        const auto band = cell.provider == ChartProvider::noaa && id.size() > 2 &&
            id[2] >= '1' && id[2] <= '6' ? static_cast<unsigned>(id[2] - '0') : localBand(prepared ? prepared->cell : cell);
        // An OSEA label or light can reach the viewport even when the
        // tile's footprint misses the spatial query. Check that exact
        // installed head, preserving the catalogue's display envelope.
        const bool independent = localCell || !offline || cell.cachedParts ||
            (hasManifest && active->packRegions.empty()) ||
            (cell.oseaSlice ? cachedOseaSource(cell.source, *cell.oseaSlice, stop) : fs::is_regular_file(cell.source));
        const bool available = independent || hasManifest ||
            (cell.symbolReachOnly && cell.provider == ChartProvider::openseamap && packedChart(id).has_value());
        if (auto* candidate = add(id, band, available, prepared ? prepared->cell : cell, prepared ? prepared->polygons : noPolygons)) {
            candidate->symbolReachOnly = cell.symbolReachOnly;
            candidate->pianoOnly = cell.pianoOnly;
            // An independently installed or downloadable cell retains its own coverage.
            if (hasManifest && !cell.symbolReachOnly && !independent)
                candidate->packRegions = active->packRegions;
            if (localCell) candidate->name = cell.cell;
        }
    }
    CoverageRequest request{bounds, viewport.maxUsageBand, minimumGapArea(viewport, bounds)};
    request.quilt = viewport.quilt.get();
    if (request.quilt && viewport.center) {
        const auto [lon, lat] = *viewport.center;
        request.center = Point{center.x + std::remainder(lon - center.x, 360.), lat};
    }
    if (rasterOnly && viewport.view) {
        request.rasterDisplayScale = viewport.rasterSelectionScale > 0
            ? viewport.rasterSelectionScale : displayedScale(*viewport.view);
    }
    return selectCoverage(request, ordered, stop);
}

std::vector<InventoryRevision> installedPacks(Bounds bounds, bool noaa, std::span<const ChartInventoryCell> local,
                                              std::stop_token stop) {
    std::vector<InventoryRevision> matches;
    std::map<std::string, std::size_t, std::less<>> seen;
    for (const auto& root : chartPackRoots()) {
        checkStop(stop);
        const auto name = root.parent_path().filename().string();
        const auto provider = name.starts_with("noaa-") ? ChartProvider::noaa :
            name.starts_with("osea-") ? ChartProvider::openseamap :
            name == "brazil-raster" ? ChartProvider::brasil : ChartProvider::peru;
        if (provider == ChartProvider::noaa ? !noaa :
            std::ranges::none_of(local, [&](const auto& cell) { return cell.provider == provider; })) continue;
        if (!packIntersects(root, bounds.west, bounds.south, bounds.east, bounds.north)) continue;
        const auto region = packRegionMask(root);
        for (auto& item : packInventory(root)->candidates("installed", bounds, provider)) {
            checkStop(stop);
            if (item.status != InventoryStatus::prepared || item.generationManifest.empty()) continue;
            const auto [entry, first] = seen.emplace(item.identity, matches.size());
            if (region) (first ? item : matches[entry->second]).packRegions.push_back(region);
            if (!first) continue;
            // Transient, resolved only for the availability check in visibleCells.
            item.generationManifest = root / item.generationManifest;
            matches.push_back(std::move(item));
        }
    }
    return matches;
}

std::vector<Record> coverageRecords(std::span<const ChartInventoryCell> cells, std::stop_token stop) {
    std::vector<Record> records;
    for (const auto& cell : cells) {
        checkStop(stop);
        const auto band = localBand(cell);
        const auto id = cell.id();
        for (auto coverage : cell.coverage) {
            if (coverage.east < coverage.west) coverage.east += 360;
            if (coverage.valid()) records.push_back({id, coverage, {}, {}, {}, {}, cell.compilationScale, band,
                                                     isRasterProvider(cell.provider), cell.symbolReachOnly});
        }
    }
    return records;
}

// Keep the radius test spherical. Schedule *within* that circle in expanding
// half-screen rings so a fast pan cannot send work past a nearer strip of
// coverage. Use the closest edge, including for sheets crossing the date line.
struct NearbyRank {
    double ring{};
    unsigned bandGap{};
    double distance{};
    double bearing{};
    auto operator<=>(const NearbyRank&) const = default;
};

NearbyRank nearbyRank(const ChartViewport& viewport, Point center, const Record& record,
                      double distance, ChartMotion motion) {
    const auto& box = record.coverage;
    const auto& area = viewport.area;
    const double width = area.east - area.west + (area.east < area.west ? 360 : 0);
    const double dx = std::remainder(box.center().x - center.x, 360.0);
    const double x = std::copysign(std::max(0.0, std::abs(dx) - (box.east - box.west) * 0.5), dx);
    const double y = std::clamp(center.y, box.south, box.north) - center.y;
    const auto radius = std::max(std::abs(x) / std::max(1e-9, width * 0.5),
                                 std::abs(y) / std::max(1e-9, (area.north - area.south) * 0.5));
    const auto ring = std::max(0.0, std::ceil(radius) - 1);
    const double east = x * std::cos(center.y * radians);
    const auto heading = std::hypot(motion.east, motion.north);
    const double bearing = std::atan2(east, y);
    if (heading > 0 && distance > 0) {
        const double alignment = std::cos(bearing - std::atan2(motion.east, motion.north));
        distance *= 1.0 - 0.5 * alignment;
    }
    // A multiplicative bonus alone cannot distinguish two scales covering
    // the centre (both distances are zero). Predict exactly one band ahead.
    const int predicted = std::clamp(int(viewport.maxUsageBand) + motion.zoom, 1, 6);
    const auto gap = static_cast<unsigned>(std::abs(int(record.band()) - predicted));
    return {ring, gap, distance, bearing};
}

#ifdef _WIN32
// Looking for one file takes about 18 us on Windows, or 18 ms for the thousand
// cells near a busy harbor, each time the view moves offline. Listing the cached
// packages answers for all of them: 2 ms for a thousand cells and up to 20 ms for
// every NOAA cell, so only a long search is worth it. Keep the list for a second,
// as a gesture asks several times. Only read-ahead uses it: a package that came
// or went meanwhile can wait. Linux finds a thousand files in 1 ms, sooner than it
// lists them.
constexpr std::size_t minimumListedArchives = 512;
using ArchiveNames = std::unordered_set<fs::path::string_type>;

// Windows opens a file whatever the case of its name.
fs::path::string_type archiveName(const fs::path& name) {
    auto result = name.native();
    for (auto& letter : result) {
        if (letter >= 'a' && letter <= 'z') letter -= 'a' - 'A';
    }
    return result;
}

std::shared_ptr<const ArchiveNames> listedArchives(const fs::path& directory) {
    using Clock = std::chrono::steady_clock;
    static std::mutex mutex;
    static fs::path listed;
    static Clock::time_point expires;
    static std::shared_ptr<const ArchiveNames> last;
    const std::lock_guard lock(mutex);
    if (last && listed == directory && Clock::now() < expires) return last;
    last.reset();
    auto names = std::make_shared<ArchiveNames>();
    std::error_code error;
    fs::directory_iterator entry(directory, error);
    for (; !error && entry != fs::directory_iterator{}; entry.increment(error)) {
        std::error_code ignored;
        if (entry->path().extension() == ".zip" && entry->is_regular_file(ignored))
            names->insert(archiveName(entry->path().filename()));
    }
    if (error) return nullptr;
    listed = directory;
    expires = Clock::now() + std::chrono::seconds(1);
    return last = std::move(names);
}
#endif

NoaaViewSelection nearestCells(Point center, std::span<const std::span<const Record>> sources,
                               const std::vector<std::string>& visible, const fs::path& downloadDir,
                               bool offline, std::stop_token stop, double prefetchNm,
                               const ChartViewport* viewport = nullptr, NoaaMotion motion = {}) {
    const std::set<std::string_view> visibleIds(visible.begin(), visible.end());
    const double centerLatitude = center.y * radians;
    const double sine = std::sin(centerLatitude);
    const double cosine = std::cos(centerLatitude);
    const double angularRadius = prefetchNm * metresPerNauticalMile / meanEarthRadius;
    const double halfRadiusSine = std::sin(angularRadius * 0.5);
    const double limit = halfRadiusSine * halfRadiusSine;
    // Visible work is independent of read-ahead. Prefer surface coverage
    // before symbol spill, then coarse bands and the centre of each band.
    using VisibleRank = std::tuple<bool, unsigned, unsigned, double>;
    std::map<std::string_view, VisibleRank> onScreen;
    std::map<std::string_view, NearbyRank> nearby;
    for (const auto& record : sources | std::views::join) {
        checkStop(stop);
        if (record.polygon.exclusion || withdrawn(record.status)) continue;
        const auto& bounds = record.coverage;
        if (visibleIds.contains(record.cell)) {
            const auto scale = record.raster ? std::numeric_limits<unsigned>::max() - record.compilationScale : 0U;
            const double distance = viewport && viewport->view ? coverageScreenDistance(*viewport->view, bounds)
                : std::hypot(std::max(0.0, std::abs(std::remainder(bounds.center().x - center.x, 360.0)) -
                                          (bounds.east - bounds.west) * 0.5) * cosine,
                             std::clamp(center.y, bounds.south, bounds.north) - center.y);
            // Peru's sparse river sheets can enter the edge of a port view
            // at a coarser band. Show the chart under the camera first.
            const bool focus = record.raster && record.cell.starts_with("peru:") && distance == 0;
            const VisibleRank rank{record.symbolReachOnly, focus ? 0U : record.band(), scale, distance};
            const auto [entry, inserted] = onScreen.try_emplace(record.cell, rank);
            if (!inserted) entry->second = std::min(entry->second, rank);
            continue;
        }
        if (prefetchNm == 0 ||
            std::max(bounds.south - center.y, center.y - bounds.north) * radians > angularRadius) continue;
        // The nearest longitude is on the nearest world copy of the rectangle.
        // For that longitude, maximize the spherical dot product over latitude.
        const double delta = std::abs(std::remainder(bounds.center().x - center.x, 360.0));
        const double longitudeGap = std::max(0.0, delta - (bounds.east - bounds.west) * 0.5);
        const double longitudeFactor = cosine * std::cos(longitudeGap * radians);
        const double south = bounds.south * radians;
        const double north = bounds.north * radians;
        const double closest = std::clamp(longitudeGap == 0 ? centerLatitude : std::atan2(sine, longitudeFactor),
                                          south, north);
        // Compare half-angle distances so a tiny radius does not round to the
        // same cosine as a point either inside or outside the chart.
        const double halfLongitudeSine = std::sin(longitudeGap * radians * 0.5);
        const double longitudeHaversine = halfLongitudeSine * halfLongitudeSine;
        const auto haversine = [&](double latitude) {
            const double halfLatitudeSine = std::sin((latitude - centerLatitude) * 0.5);
            return halfLatitudeSine * halfLatitudeSine + cosine * std::cos(latitude) * longitudeHaversine;
        };
        const double distance = std::min({1.0, haversine(closest), haversine(south), haversine(north)});
        if (distance > limit) continue;
        // Explicit radius downloads retain their exact nearest-first ordering.
        const auto rank = viewport ? nearbyRank(*viewport, center, record, 2 * std::asin(std::sqrt(distance)), motion)
                                   : NearbyRank{0, 0, distance};
        const auto [entry, inserted] = nearby.try_emplace(record.cell, rank);
        if (!inserted) entry->second = std::min(entry->second, rank);
    }

    NoaaViewSelection selection;
    const auto collect = [&]<class Rank>(const std::map<std::string_view, Rank>& ranks, std::vector<std::string>& ids) {
        // Sort compact keys once. Avoid looking up both names in a map on
        // every comparison, particularly for large offline radius requests.
        std::vector<std::pair<Rank, std::string_view>> ordered;
        ordered.reserve(ranks.size());
        for (const auto& [id, rank] : ranks) ordered.emplace_back(rank, id);
        std::ranges::sort(ordered);
        ids.reserve(ordered.size());
        for (const auto& item : ordered) {
            checkStop(stop);
            ids.emplace_back(item.second);
        }
    };
    collect(onScreen, selection.visible);
    collect(nearby, selection.nearby);
    if (offline) {
#ifdef _WIN32
        const auto archives = selection.nearby.size() < minimumListedArchives ? nullptr : listedArchives(downloadDir);
#endif
        std::erase_if(selection.nearby, [&](const auto& id) {
            checkStop(stop);
#ifdef _WIN32
            if (archives) return id.find(':') == id.npos && !archives->contains(archiveName(fs::path(id + ".zip")));
#endif
            return id.find(':') == id.npos && !fs::is_regular_file(downloadDir / (id + ".zip"));
        });
    }
    return selection;
}

} // namespace

NoaaArea parseNoaaArea(std::string_view coordinates, std::string_view option) {
    NoaaArea area{};
    for (auto* field : {&area.west, &area.south, &area.east, &area.north}) {
        const auto comma = coordinates.find(',');
        auto part = coordinates.substr(0, comma);
        const auto value = readNumber(part);
        if (!value || !trim(part).empty() || (field == &area.north) != (comma == std::string_view::npos)) {
            throw std::invalid_argument(std::string(option) + " requires WEST,SOUTH,EAST,NORTH in decimal degrees");
        }
        *field = *value;
        if (comma != std::string_view::npos) {
            coordinates.remove_prefix(comma + 1);
        }
    }
    if (!validArea(area)) {
        throw std::invalid_argument(std::string(option) +
                                    " requires longitude in [-180,180], latitude in [-90,90], and a nonempty area");
    }
    return area;
}

std::vector<std::string> noaaCellsForArea(const NoaaArea& area, const fs::path& cacheDir, bool refresh,
                                         bool offline, std::stop_token stop) {
    const auto bounds = areaBounds(area);
    if (offline && hasNoaaPacks() && !fs::exists(cacheDir / "noaa" / "catalog-v1.txt")) {
        std::vector<ChartInventoryCell> cells;
        for (auto& item : installedPacks(bounds, true, {}, stop)) cells.push_back(std::move(item.cell));
        return cellsForArea(bounds, coverageRecords(cells, stop), stop);
    }
    return cellsForArea(bounds, openCatalog(cacheDir / "noaa", refresh, offline, stop)->records, stop);
}

NoaaViewport noaaViewport(View view, Point logicalSize, double symbolMargin) {
    // Cells that relief lifts partly into view are visible too.
    const auto visibleSize = displayedSize(view, logicalSize);
    const auto bounds = viewportBounds(view, visibleSize);
    constexpr double radius = metersPerDegree / radians;
    const auto latitude = [&](double y) {
        return std::atan(std::sinh(std::clamp(y, -worldWidth * 0.5, worldWidth * 0.5) / radius)) / radians;
    };
    const auto longitude = [](double x) {
        return std::clamp(std::remainder(x, worldWidth) / metersPerDegree, -180.0, 180.0);
    };
    const bool wholeWorld = bounds.east - bounds.west >= worldWidth * (1.0 - 1e-12);
    const NoaaArea area{wholeWorld ? -180.0 : longitude(bounds.west), latitude(bounds.south),
                        wholeWorld ? 180.0 : longitude(bounds.east), latitude(bounds.north)};

    // Promote progressively from overview to berthing as display scale approaches
    // each NOAA usage band, using ground distance and the ENC display pixel size.
    const double scale = displayedScale(view);
    const auto margin = symbolMargin + 0.25 * std::min(logicalSize.x, logicalSize.y);
    return {area, chartBandForScale(scale), std::pair{longitude(view.center.x), latitude(view.center.y)}, view,
            ChartPageRequest{viewportBounds(view, logicalSize, symbolMargin),
                             viewportBounds(view, logicalSize, margin), view.metersPerPixel,
                             viewportBounds(view, logicalSize)}, visibleSize};
}

std::vector<std::string> noaaCellsForViewport(const NoaaViewport& viewport, const fs::path& cacheDir,
                                             bool refresh, bool offline, std::stop_token stop) {
    return noaaCellsForViewportAndNearby(viewport, cacheDir, refresh, offline, stop, 0).visible;
}

NoaaViewSelection noaaCellsForViewportAndNearby(const NoaaViewport& viewport, const fs::path& cacheDir,
                                                bool refresh, bool offline, std::stop_token stop,
                                                unsigned prefetchNm, NoaaMotion motion,
                                                std::span<const std::string> unavailable) {
    return chartCellsForViewportAndNearby(viewport, {}, cacheDir, true, refresh, offline, stop, prefetchNm,
                                         motion, unavailable);
}

NoaaViewSelection chartCellsForViewportAndNearby(const NoaaViewport& viewport,
                                                 std::span<const ChartInventoryCell> local, const fs::path& cacheDir,
                                                 bool includeNoaa, bool refresh, bool offline, std::stop_token stop,
                                                 unsigned prefetchNm, NoaaMotion motion,
                                                 std::span<const std::string> unavailable) {
    const auto bounds = areaBounds(viewport.area);
    const auto downloads = cacheDir / "noaa";
    const bool packedOnly = offline && includeNoaa && hasNoaaPacks() && !fs::exists(downloads / "catalog-v1.txt");
    const auto catalog = includeNoaa && !packedOnly ? openCatalog(downloads, refresh, offline, stop) : nullptr;
    const auto packed = installedPacks(bounds, includeNoaa, local, stop);
    std::vector<ChartInventoryCell> combined;
    if (packedOnly) {
        combined.assign(local.begin(), local.end());
        for (const auto& item : packed) {
            if (item.cell.provider == ChartProvider::noaa) combined.push_back(item.cell);
        }
        local = combined;
    }
    const auto localRecords = coverageRecords(local, stop);
    const std::array sources{catalog ? std::span<const Record>{catalog->records} : std::span<const Record>{},
                             std::span<const Record>{localRecords}};
    auto visible = visibleCells(viewport, bounds, catalog.get(), local, downloads, offline, unavailable, stop, false, packed);
    if (std::ranges::any_of(local, [](const auto& cell) { return isRasterProvider(cell.provider); })) {
        auto raster = visibleCells(viewport, bounds, nullptr, local, downloads, offline, unavailable, stop, true, packed);
        if (visible.charts.empty()) visible.targetBand = raster.targetBand;
        visible.charts.insert(visible.charts.end(), raster.charts.begin(), raster.charts.end());
        visible.unavailable.insert(visible.unavailable.end(), raster.unavailable.begin(), raster.unavailable.end());
        visible.truncated |= raster.truncated;
        std::ranges::move(raster.stack, std::back_inserter(visible.stack));
    }
    const auto center = viewport.center ? Point{viewport.center->first, viewport.center->second} : bounds.center();
    auto selection = nearestCells(center, sources, visible.charts, downloads, offline, stop, prefetchNm,
                                  &viewport, motion);
    selection.stack = std::move(visible.stack);
    if (viewport.quilt && !viewport.quilt->reference.empty()) {
        auto& ids = selection.visible;
        const auto chosen = std::ranges::find(ids, viewport.quilt->reference);
        if (chosen != ids.end()) std::rotate(ids.begin(), chosen, std::next(chosen));
    }
    // Prefetch skips charts that failed recently, as loading does.
    std::erase_if(selection.nearby, [&](const std::string& cell) {
        return isCommunityChart(cell) || (viewport.quilt && viewport.quilt->hidden.contains(cell)) ||
            std::ranges::find(unavailable, cell) != unavailable.end();
    });
    selection.targetBand = visible.targetBand;
    selection.unavailable = std::move(visible.unavailable);
    selection.truncated = visible.truncated;
    return selection;
}

std::vector<std::string> rankChartReadAhead(const ChartViewport& viewport,
    std::span<const ChartInventoryCell> cells, unsigned radiusNm, ChartMotion motion, std::stop_token stop) {
    const auto center = viewport.center ? Point{viewport.center->first, viewport.center->second}
                                        : areaBounds(viewport.area).center();
    const auto records = coverageRecords(cells, stop);
    const std::array sources{std::span<const Record>{records}};
    return nearestCells(center, sources, {}, {}, false, stop, radiusNm, &viewport, motion).nearby;
}

std::vector<std::string> allNoaaCells(const fs::path& cacheDir, bool refresh, bool offline, std::stop_token stop) {
    std::set<std::string> ids;
    for (const auto& record : loadCatalog(cacheDir / "noaa", refresh, offline, stop)) {
        checkStop(stop);
        if (!record.polygon.exclusion && !withdrawn(record.status)) ids.insert(record.cell);
    }
    return {ids.begin(), ids.end()};
}

std::vector<std::string> chartCellsWithinRadius(Point longitudeLatitude, double radiusNm,
    std::span<const ChartInventoryCell> regional, const fs::path& cacheDir,
    bool includeNoaa, bool refresh, bool offline, std::stop_token stop) {
    const auto downloads = cacheDir / "noaa";
    // A download plan only needs published coverage, not the inventory of
    // installed or prepared generations used for viewport selection.
    const auto noaa = includeNoaa ? loadCatalog(downloads, refresh && !offline, offline, stop) : std::vector<Record>{};
    const auto regionalRecords = coverageRecords(regional, stop);
    const std::array records{std::span<const Record>(noaa), std::span<const Record>(regionalRecords)};
    return nearestCells(longitudeLatitude, records, {}, downloads, /*offline=*/false, stop, radiusNm).nearby;
}

std::vector<InventoryRevision> cachedNoaaChartFootprints(const fs::path& cacheDir, std::stop_token stop) {
    const auto downloads = cacheDir / "noaa";
    const auto index = downloads / "catalog-v1.txt";
    std::error_code error;
    if (!fs::is_regular_file(index, error)) return {};
    auto records = readIndex(index, stop);
    std::map<std::string, bool, std::less<>> present;
    std::erase_if(records, [&](const Record& record) {
        checkStop(stop);
        const auto [item, inserted] = present.try_emplace(record.cell);
        if (inserted) item->second = fs::is_regular_file(downloads / (record.cell + ".zip"), error);
        return !item->second;
    });
    return inventoryRecords(records, downloads, {});
}

} // namespace chart
