/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "noaa/noaa_catalog.hpp"
#include "charts/chart_plan.hpp"
#include "core/chart.hpp"
#include "core/navigation.hpp"
#include "downloader/downloads.hpp"
#include "noaa/noaa_cell.hpp"

#include <libxml/xmlreader.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <tuple>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr auto catalogFormat = "NOAA-ENC-COVERAGE-1";
constexpr std::size_t maxRecords = 100'000;
constexpr std::uintmax_t maxIndexBytes = 16U << 20;
constexpr double radians = 0.017453292519943295;
constexpr double meanEarthRadius = 6'371'008.8;
constexpr double metresPerNauticalMile = 1'852.0;

struct Record {
    std::string cell;
    Bounds coverage;
    unsigned localBand{}; // On NOAA records the band is in the cell name.

    [[nodiscard]] unsigned band() const {
        return localBand ? localBand : static_cast<unsigned>(cell[2] - '0');
    }
    [[nodiscard]] bool available(const fs::path& downloadDir, bool offline) const {
        return localBand || !offline || fs::is_regular_file(downloadDir / (cell + ".zip"));
    }
};

unsigned bandForScale(double scale) {
    constexpr std::array bandScales{2'000'000.0, 700'000.0, 200'000.0, 65'000.0, 15'000.0};
    return 1U + static_cast<unsigned>(std::ranges::count_if(bandScales, [&](double limit) { return scale <= limit; }));
}

class TemporaryCatalog {
public:
    explicit TemporaryCatalog(const fs::path& parent) {
        fs::create_directories(parent);
        auto pattern = (parent / ".catalog-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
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

Bounds normalizeCoverage(Bounds bounds) {
    const double center = bounds.center().x;
    const double shift = std::remainder(center, 360.0) - center;
    bounds.west += shift;
    bounds.east += shift;
    return bounds;
}

std::vector<Record> readIndex(const fs::path& path, std::stop_token stop) {
    if (fs::file_size(path) > maxIndexBytes) {
        throw std::runtime_error("Cached NOAA ENC catalog exceeds the size limit");
    }
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    std::string format;
    std::size_t count{};
    if (!(input >> format >> count) || format != catalogFormat || count == 0 || count > maxRecords) {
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
        output << record.cell << ' ' << bounds.west << ' ' << bounds.south << ' '
               << bounds.east << ' ' << bounds.north << '\n';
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
            xmlReaderForFile(input.c_str(), nullptr,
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
        } else if (identification_ >= 0 && depth == identification_ + 3 && name == "title" &&
                   cell_.empty()) {
            const XmlText value(xmlTextReaderReadString(reader));
            const auto id = xmlValue(value);
            if (id.starts_with("US") && id.size() == 8 && id[2] >= '1' && id[2] <= '6' &&
                id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == std::string_view::npos) {
                cell_ = id;
            }
        } else if (!cell_.empty()) {
            readCoverage(reader, name, depth);
        }
    }

    void readCoverage(xmlTextReaderPtr reader, std::string_view name, int depth) {
        if (name == "exterior" && !xmlTextReaderIsEmptyElement(reader)) {
            exterior_ = depth;
            bounds_ = {};
            previousLongitude_.reset();
        } else if (exterior_ >= 0 && (name == "pos" || name == "posList")) {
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
            const double continuous = previousLongitude_
                ? *previousLongitude_ + std::remainder(*longitude - *previousLongitude_, 360.0)
                : *longitude;
            previousLongitude_ = continuous;
            bounds_.include({continuous, *latitude});
            coordinates = trim(coordinates);
        }
    }

    void end(int depth) {
        if (depth == exterior_) {
            if (bounds_.valid()) {
                const auto coverage = normalizeCoverage(bounds_);
                if (validCoverage(coverage)) {
                    if (records_.size() == maxRecords) {
                        throw std::runtime_error("NOAA ENC product catalog exceeds the coverage record limit");
                    }
                    records_.push_back({cell_, coverage});
                }
            }
            exterior_ = -1;
        } else if (depth == identification_) {
            identification_ = -1;
            cell_.clear();
        }
    }

    int identification_{-1};
    int exterior_{-1};
    Bounds bounds_;
    std::optional<double> previousLongitude_;
    std::string cell_;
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

// Every viewport change selects cells, so keep the parsed index in memory
// until its file changes. With --refresh, download the catalog once per
// process rather than on every viewport change.
std::shared_ptr<const std::vector<Record>> openCatalog(const fs::path& directory, bool refresh, bool offline,
                                                       std::stop_token stop) {
    struct Loaded {
        std::uintmax_t size{};
        fs::file_time_type modified{};
        bool refreshed{};
        std::shared_ptr<const std::vector<Record>> records;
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
    if (const auto current = identity(); entry.records && current &&
        *current == std::pair{entry.size, entry.modified} && (!download || entry.refreshed)) {
        return entry.records;
    }
    auto records = std::make_shared<const std::vector<Record>>(
        loadCatalog(directory, download && !entry.refreshed, offline, stop));
    if (const auto current = identity()) {
        entry = {current->first, current->second, entry.refreshed || download, records};
    }
    return records;
}

// Coverage is in degrees.
double coverageScreenDistance(const View& view, Bounds coverage) {
    const auto southwest = mercator(coverage.west, coverage.south);
    const auto northeast = mercator(coverage.east, coverage.north);
    return screenDistance(view, {southwest.x, southwest.y, northeast.x, northeast.y});
}

// Cells nearest the middle of the screen first; equally near cells keep their order.
void sortByScreenDistance(std::vector<std::string>& cells, const View& view, const std::vector<Record>& records,
                          std::stop_token stop) {
    // Owned keys: sorting moves the strings, so views into `cells` would change underneath the map.
    std::map<std::string, double, std::less<>> distances;
    for (const auto& cell : cells) distances.try_emplace(cell, std::numeric_limits<double>::infinity());
    for (const auto& record : records) {
        checkStop(stop);
        if (const auto found = distances.find(record.cell); found != distances.end()) {
            found->second = std::min(found->second, coverageScreenDistance(view, record.coverage));
        }
    }
    std::ranges::stable_sort(cells, {}, [&](const std::string& cell) { return distances.at(cell); });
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

CoverageSelection visibleCells(const NoaaViewport& viewport, Bounds bounds,
                               const std::vector<Record>& records, const fs::path& downloadDir,
                               bool offline, std::span<const std::string> unavailable, std::stop_token stop) {
    const Point center = bounds.center();
    const double longitudeScale = std::cos(center.y * radians);
    std::map<std::string_view, CoverageCandidate> candidates;
    for (const auto& record : records) {
        checkStop(stop);
        const double recordCenter = record.coverage.center().x;
        const double delta = std::remainder(recordCenter - center.x, 360.0);
        const double nearest = center.x + delta - recordCenter;
        for (const auto shift : {nearest, nearest - 360.0, nearest + 360.0}) {
            auto coverage = record.coverage;
            coverage.west += shift;
            coverage.east += shift;
            const auto clipped = intersection(bounds, coverage);
            if (!hasArea(clipped)) continue;
            const double distance = std::hypot(delta * longitudeScale, record.coverage.center().y - center.y);
            auto [entry, added] = candidates.try_emplace(record.cell);
            auto& candidate = entry->second;
            if (added) {
                candidate.id = record.cell;
                candidate.band = record.band();
                candidate.distance = distance;
                candidate.usable = record.available(downloadDir, offline);
            }
            candidate.distance = std::min(candidate.distance, distance);
            candidate.footprints.push_back(clipped);
        }
    }
    std::vector<CoverageCandidate> ordered;
    ordered.reserve(candidates.size());
    for (auto& [cell, candidate] : candidates) {
        checkStop(stop);
        candidate.usable = candidate.usable && std::ranges::find(unavailable, candidate.id) == unavailable.end();
        ordered.push_back(std::move(candidate));
    }
    return selectCoverage({bounds, viewport.maxUsageBand, minimumGapArea(viewport, bounds)}, ordered, stop);
}

NoaaViewSelection nearestCells(Point center, const std::vector<Record>& records,
                               const std::vector<std::string>& visible, const fs::path& downloadDir,
                               bool offline, std::stop_token stop, unsigned prefetchNm,
                               unsigned band = 0, NoaaMotion motion = {}, const std::optional<View>& view = {}) {
    const double heading = std::hypot(motion.east, motion.north);
    const std::set<std::string_view> visibleIds(visible.begin(), visible.end());
    const double sine = std::sin(center.y * radians);
    const double cosine = std::cos(center.y * radians);
    const double angularRadius = prefetchNm * metresPerNauticalMile / meanEarthRadius;
    const double limit = std::cos(angularRadius);
    struct Candidate {
        double negativeCosineDistance;
        double rank;
        bool local;
    };
    std::map<std::string_view, Candidate> distances;
    std::map<std::string_view, double> onScreenDistances;
    for (const auto& record : records) {
        checkStop(stop);
        const auto& bounds = record.coverage;
        const bool onScreen = visibleIds.contains(record.cell);
        if (onScreen && view) {
            const auto distance = coverageScreenDistance(*view, bounds);
            const auto [entry, inserted] = onScreenDistances.try_emplace(record.cell, distance);
            if (!inserted) entry->second = std::min(entry->second, distance);
        }
        if (!onScreen && (prefetchNm == 0 ||
            std::max(bounds.south - center.y, center.y - bounds.north) * radians > angularRadius)) {
            continue;
        }
        // The nearest longitude is on the nearest world copy of the rectangle.
        // For that longitude, maximize the spherical dot product over latitude.
        const double delta = std::abs(std::remainder(bounds.center().x - center.x, 360.0));
        const double longitudeGap = std::max(0.0, delta - (bounds.east - bounds.west) * 0.5);
        const double longitudeFactor = cosine * std::cos(longitudeGap * radians);
        const double south = bounds.south * radians;
        const double north = bounds.north * radians;
        const auto proximity = [&](double latitude) {
            return sine * std::sin(latitude) + longitudeFactor * std::cos(latitude);
        };
        const double closest = std::clamp(std::atan2(sine, longitudeFactor), south, north);
        const double cosineDistance = std::min(1.0, std::max({proximity(closest), proximity(south), proximity(north)}));
        if (onScreen || cosineDistance >= limit) {
            // Rank by distance, scaled down for cells ahead of the motion and
            // in the band being zoomed toward, and up for cells behind.
            double rank = std::acos(cosineDistance);
            if (heading > 0) {
                const double east = std::remainder(bounds.center().x - center.x, 360.0) * cosine;
                const double north = bounds.center().y - center.y;
                if (const double length = std::hypot(east, north); length > 0) {
                    rank *= 1.0 - 0.5 * (east * motion.east + north * motion.north) / (length * heading);
                }
            }
            const auto cellBand = record.band();
            if ((motion.zoom > 0 && cellBand > band) || (motion.zoom < 0 && cellBand < band)) rank *= 0.6;
            const Candidate candidate{-cosineDistance, rank, record.localBand != 0};
            const auto [entry, inserted] = distances.try_emplace(record.cell, candidate);
            if (!inserted && -cosineDistance < entry->second.negativeCosineDistance) {
                entry->second = candidate;
            }
        }
    }

    // Cells on screen come first, from the middle of the screen outward. Those
    // beyond the visible limit are then prefetched ahead of cells off screen.
    std::vector<std::tuple<bool, double, double, std::string_view>> ordered;
    ordered.reserve(distances.size());
    for (const auto& [cell, candidate] : distances) {
        const auto onScreen = onScreenDistances.find(cell);
        ordered.emplace_back(!visibleIds.contains(cell),
                             onScreen != onScreenDistances.end() ? onScreen->second : candidate.rank,
                             candidate.negativeCosineDistance, cell);
    }
    std::ranges::sort(ordered);
    NoaaViewSelection selection;
    for (const auto& [offScreen, rank, negativeCosineDistance, cell] : ordered) {
        checkStop(stop);
        if (visibleIds.contains(cell)) {
            selection.visible.emplace_back(cell);
        } else if (prefetchNm != 0 && -negativeCosineDistance >= limit &&
                   (distances.at(cell).local || !offline || fs::is_regular_file(downloadDir / (std::string(cell) + ".zip")))) {
            selection.nearby.emplace_back(cell);
        }
    }
    return selection;
}

} // namespace

NoaaArea parseNoaaArea(std::string_view coordinates) {
    NoaaArea area{};
    for (auto* field : {&area.west, &area.south, &area.east, &area.north}) {
        const auto comma = coordinates.find(',');
        auto part = coordinates.substr(0, comma);
        const auto value = readNumber(part);
        if (!value || !trim(part).empty() || (field == &area.north) != (comma == std::string_view::npos)) {
            throw std::invalid_argument("--area requires four decimal coordinates in west,south,east,north order");
        }
        *field = *value;
        if (comma != std::string_view::npos) {
            coordinates.remove_prefix(comma + 1);
        }
    }
    if (!validArea(area)) {
        throw std::invalid_argument("--area requires longitude in [-180,180], latitude in [-90,90], and a nonempty area");
    }
    return area;
}

std::vector<std::string> noaaCellsForArea(const NoaaArea& area, const fs::path& cacheDir, bool refresh,
                                         bool offline, std::stop_token stop) {
    const auto bounds = areaBounds(area);
    return cellsForArea(bounds, *openCatalog(cacheDir / "noaa", refresh, offline, stop), stop);
}

NoaaViewport noaaViewport(View view, Point logicalSize) {
    // Cells that relief lifts partly into view are visible too.
    const auto bounds = viewportBounds(view, displayedSize(view, logicalSize));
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
    const double scale = view.metersPerPixel / (std::cosh(view.center.y / radius) * metresPerDisplayPixel);
    return {area, bandForScale(scale), std::pair{longitude(view.center.x), latitude(view.center.y)}, view};
}

std::vector<std::string> noaaCellsForViewport(const NoaaViewport& viewport, const fs::path& cacheDir,
                                             bool refresh, bool offline, std::stop_token stop) {
    const auto bounds = areaBounds(viewport.area);
    const auto downloads = cacheDir / "noaa";
    const auto catalog = openCatalog(downloads, refresh, offline, stop);
    auto cells = visibleCells(viewport, bounds, *catalog, downloads, offline, {}, stop).charts;
    if (viewport.view) sortByScreenDistance(cells, *viewport.view, *catalog, stop);
    return cells;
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
    std::shared_ptr<const std::vector<Record>> catalog;
    if (includeNoaa) catalog = openCatalog(downloads, refresh, offline, stop);
    std::vector<Record> combined;
    if (catalog && !local.empty()) combined = *catalog;
    for (const auto& cell : local) {
        checkStop(stop);
        const unsigned band = cell.usageBand >= 1 && cell.usageBand <= 6 ? cell.usageBand
                                                                       : bandForScale(cell.compilationScale);
        const auto id = cell.id();
        for (const auto coverage : cell.coverage) combined.push_back({id, coverage, band});
    }
    const auto& records = catalog && local.empty() ? *catalog : combined;
    auto visible = visibleCells(viewport, bounds, records, downloads, offline, unavailable, stop);
    const auto center = viewport.center ? Point{viewport.center->first, viewport.center->second} : bounds.center();
    auto selection = nearestCells(center, records, visible.charts, downloads, offline, stop, prefetchNm,
                                  viewport.maxUsageBand, motion, viewport.view);
    // Prefetch skips charts that failed recently, as loading does.
    std::erase_if(selection.nearby, [&](const std::string& cell) {
        return std::ranges::find(unavailable, cell) != unavailable.end();
    });
    selection.targetBand = visible.targetBand;
    selection.unavailable = std::move(visible.unavailable);
    selection.truncated = visible.truncated;
    return selection;
}

std::vector<ChartInventoryCell> noaaChartInventory(const fs::path& cacheDir, bool refresh, bool offline,
                                                   std::stop_token stop) {
    const auto downloads = cacheDir / "noaa";
    const auto catalog = openCatalog(downloads, refresh, offline, stop);
    std::map<std::string_view, ChartInventoryCell> byCell;
    for (const auto& record : *catalog) {
        checkStop(stop);
        auto [entry, inserted] = byCell.try_emplace(record.cell);
        auto& cell = entry->second;
        if (inserted) {
            cell.provider = ChartProvider::noaa;
            cell.source = downloads / (record.cell + ".zip");
            cell.cell = record.cell;
            cell.usageBand = record.band();
        }
        cell.coverage.push_back(record.coverage);
    }
    std::vector<ChartInventoryCell> result;
    result.reserve(byCell.size());
    for (auto& [name, cell] : byCell) result.push_back(std::move(cell));
    return result;
}

} // namespace chart
