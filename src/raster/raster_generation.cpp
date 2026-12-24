/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "raster/raster_generation.hpp"
#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/bsb_chart.hpp"
#include "raster/raster_tile_cache.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "cache/cache_paths.hpp"
#include "cache/source_fingerprint.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <compare>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <locale>
#include <ostream>
#include <ranges>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <tuple>

#include "charts/pack_roots.hpp"

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view manifestVersion = "BBN-RASTER-2";
constexpr std::string_view manifestName = "raster.manifest";
constexpr std::string_view samplingFloorName = "raster-sampling-floor.v1";
constexpr std::string_view importedVersionPrefix = "local-raster:";
constexpr std::size_t maxManifestBytes = 512 * 1024;
constexpr std::size_t maxPanels = 64;
constexpr unsigned tilePixels = 256;
constexpr unsigned guardPixels = 1;
constexpr std::size_t tileOverhead = sizeof(ChartRasterTile) + sizeof(std::shared_ptr<const ChartRasterTile>);
constexpr std::size_t minTileBytes = tilePixels * tilePixels * 4 + tileOverhead;
constexpr std::size_t maxPageBytes = 16 * 1024 * 1024;
constexpr unsigned levelsPerOctave = 4;
constexpr unsigned maxTileLevel = 28 * levelsPerOctave;

struct Panel {
    fs::path member;
    Bounds bounds;
    unsigned scale{};
    std::string number, title, edition, revision, publicationDate, notice, noticeDate;
    std::string depthUnits{};
};

struct Sheet {
    std::string title;
    std::vector<Panel> panels;
    std::optional<double> samplingFloor{};
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Raster chart preparation canceled");
}

ResourceReservation reserve(const ResourceManager* resources, ResourceKind kind, std::size_t bytes) {
    if (!resources) return {};
    auto reservation = resources->tryReserve(kind, bytes);
    if (!reservation) throw ResourcePressure("Raster chart exceeds the available resource budget");
    return std::move(*reservation);
}

class StagingDirectory {
public:
    explicit StagingDirectory(const fs::path& parent, std::string_view prefix = ".raster-staging-") {
        auto pattern = (parent / (std::string(prefix) + "XXXXXX")).string();
        if (!chart::platform::mkdtemp(pattern.data())) {
            throw std::system_error(errno, std::generic_category(), "Create raster staging directory");
        }
        path = std::move(pattern);
    }
    ~StagingDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    StagingDirectory(const StagingDirectory&) = delete;
    StagingDirectory& operator=(const StagingDirectory&) = delete;

    fs::path path;
};

std::optional<unsigned> number(std::string_view value) {
    if (value.empty()) return {};
    unsigned result{};
    const auto end = value.data() + value.size();
    if (const auto parsed = std::from_chars(value.data(), end, result);
        parsed.ec == std::errc{} && parsed.ptr == end) return result;
    return {};
}

std::optional<std::chrono::sys_days> bsbDate(std::string_view value) {
    if (value.size() != 10) return {};
    const bool iso = value[4] == '-' && value[7] == '-';
    if (!iso && (value[2] != '/' || value[5] != '/')) return {};
    const auto year = number(value.substr(iso ? 0 : 6, 4));
    const auto month = number(value.substr(iso ? 5 : 0, 2));
    const auto day = number(value.substr(iso ? 8 : 3, 2));
    if (!year || !month || !day) return {};
    const std::chrono::year_month_day date{std::chrono::year(static_cast<int>(*year)),
                                           std::chrono::month(*month), std::chrono::day(*day)};
    if (!date.ok()) return {};
    return std::chrono::sys_days(date);
}

std::string noticeDateFromManifest(std::string_view notice) {
    const auto separator = notice.rfind(" | ");
    const auto date = separator == notice.npos ? notice : notice.substr(separator + 3);
    return bsbDate(date) ? std::string(date) : std::string{};
}

template<class T>
std::span<const std::uint8_t> bytes(std::span<const T> data) {
    return {reinterpret_cast<const std::uint8_t*>(data.data()), data.size_bytes()};
}

std::string extension(const fs::path& path) {
    auto result = path.extension().string();
    std::ranges::transform(result, result.begin(), [](unsigned char c) { return std::tolower(c); });
    return result;
}

bool hasArea(Bounds bounds) {
    return bounds.valid() && bounds.west < bounds.east && bounds.south < bounds.north;
}

Bounds intersect(Bounds first, Bounds second) {
    return {std::max(first.west, second.west), std::max(first.south, second.south),
            std::min(first.east, second.east), std::min(first.north, second.north)};
}

Bounds aligned(Bounds bounds, double centre) {
    const auto shift = std::round((centre - bounds.center().x) / worldWidth) * worldWidth;
    return {bounds.west + shift, bounds.south, bounds.east + shift, bounds.north};
}

Bounds projected(Bounds extent) {
    const auto lower = mercator(extent.west, extent.south);
    const auto upper = mercator(extent.east, extent.north);
    return {lower.x, lower.y, upper.x, upper.y};
}

Bounds sheetBounds(const Sheet& sheet) {
    Bounds bounds;
    const auto reference = sheet.panels.front().bounds.center().x;
    for (const auto& panel : sheet.panels) bounds.merge(aligned(panel.bounds, reference));
    if (!hasArea(bounds) || bounds.east - bounds.west > worldWidth) {
        throw std::runtime_error("Raster chart has invalid projected coverage");
    }
    return bounds;
}

bool validPanelBounds(Bounds bounds) {
    return hasArea(bounds) && std::abs(bounds.west) <= 2 * worldWidth && std::abs(bounds.east) <= 2 * worldWidth &&
        std::abs(bounds.south) <= worldWidth / 2 + 1 && std::abs(bounds.north) <= worldWidth / 2 + 1;
}

std::optional<double> readSamplingFloor(const DatasetGeneration& generation) {
    const auto path = generation.bundle() / samplingFloorName;
    std::error_code error;
    if (fs::file_size(path, error) > 64 || error) return {};
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    double floor{};
    if (!(input >> floor) || !std::isfinite(floor) || floor < 0 || floor > worldWidth) return {};
    return floor;
}

void writeSamplingFloor(const DatasetGeneration& generation, double floor) {
    try {
        std::ostringstream output;
        output.imbue(std::locale::classic());
        output << std::setprecision(std::numeric_limits<double>::max_digits10) << floor << '\n';
        const auto content = std::move(output).str();
        publishFile(generation.bundle() / samplingFloorName, {bytes(std::span<const char>{content})});
    } catch (const std::system_error&) {
        // This derived value can be recovered from the installed KAP panel.
    }
}

Sheet readManifest(const DatasetGeneration& generation, const ResourceManager* resources, std::stop_token stop) {
    checkStop(stop);
    const auto memory = reserve(resources, ResourceKind::preparation, 4 * maxManifestBytes);
    const auto data = readWholeFile(generation.bundle() / manifestName, maxManifestBytes);
    checkStop(stop);
    std::istringstream input(std::string(data.begin(), data.end()));
    input.imbue(std::locale::classic());
    std::string version, fingerprint;
    unsigned count{};
    Sheet sheet;
    if (!(input >> version >> fingerprint >> std::quoted(sheet.title) >> count) ||
        version != manifestVersion || fingerprint != generation.version().fingerprint || !count || count > maxPanels) {
        throw std::runtime_error("Invalid raster generation manifest");
    }
    std::set<fs::path> members;
    for (unsigned i = 0; i < count; ++i) {
        checkStop(stop);
        auto& panel = sheet.panels.emplace_back();
        std::string member;
        auto& b = panel.bounds;
        if (!(input >> std::quoted(member) >> b.west >> b.south >> b.east >> b.north >> panel.scale >> std::quoted(panel.depthUnits) >>
              std::quoted(panel.number) >> std::quoted(panel.title) >> std::quoted(panel.edition) >>
              std::quoted(panel.revision) >> std::quoted(panel.publicationDate) >> std::quoted(panel.notice))) {
            throw std::runtime_error("Incomplete raster generation manifest");
        }
        const auto safe = chartArchiveMemberPath(member);
        if (!safe || extension(*safe) != ".kap" || !validPanelBounds(b) || !members.insert(*safe).second) {
            throw std::runtime_error("Invalid KAP member in raster generation manifest");
        }
        panel.member = *safe;
        panel.noticeDate = noticeDateFromManifest(panel.notice);
        if (!fs::is_regular_file(fs::symlink_status(generation.bundle() / "source" / panel.member))) {
            throw std::runtime_error("Missing KAP member from raster generation");
        }
    }
    input >> std::ws;
    if (!input.eof()) throw std::runtime_error("Unexpected data in raster generation manifest");
    sheet.samplingFloor = readSamplingFloor(generation);
    return sheet;
}

void writeManifest(const DatasetGeneration& generation, const Sheet& sheet, const fs::path& cache) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10)
        << manifestVersion << '\n' << generation.version().fingerprint << '\n'
        << std::quoted(sheet.title) << ' ' << sheet.panels.size() << '\n';
    for (const auto& panel : sheet.panels) {
        const auto& b = panel.bounds;
        out << std::quoted(panel.member.generic_string()) << ' ' << b.west << ' ' << b.south << ' ' << b.east <<
            ' ' << b.north << ' ' << panel.scale << ' ' << std::quoted(panel.depthUnits) << ' ' << std::quoted(panel.number) << ' ' <<
            std::quoted(panel.title) << ' ' << std::quoted(panel.edition) << ' ' << std::quoted(panel.revision) <<
            ' ' << std::quoted(panel.publicationDate) << ' ' << std::quoted(panel.notice) << '\n';
    }
    const auto content = std::move(out).str();
    if (content.size() > maxManifestBytes) throw std::runtime_error("Raster generation manifest exceeds size limit");
    const auto path = generation.bundle() / manifestName;
    publishFile(path, {bytes(std::span<const char>{content})}, true);
    syncGenerationArtifact(path, cache);
    if (sheet.samplingFloor) writeSamplingFloor(generation, *sheet.samplingFloor);
}

std::vector<fs::path> packageMembers(const ChartArchiveManifest& manifest, std::stop_token stop) {
    std::vector<fs::path> members;
    std::size_t panelCount{};
    std::uint64_t supportBytes{};
    for (const auto& file : manifest.files) {
        checkStop(stop);
        const auto suffix = extension(file.path);
        if (suffix == ".kap") {
            if (!file.size || file.size > maxEncArchiveBytes) {
                throw std::runtime_error("Invalid KAP member size in raster chart package");
            }
            if (++panelCount > maxPanels) throw std::runtime_error("Too many panels in a raster chart package");
            members.push_back(file.path);
        } else if ((suffix == ".bsb" || suffix == ".txt") && file.size <= 256 * 1024 &&
                   supportBytes + file.size <= 2 * 1024 * 1024 && members.size() < 256) {
            supportBytes += file.size;
            members.push_back(file.path);
        }
    }
    if (!panelCount) throw std::runtime_error("Chart package contains no KAP panel");
    return members;
}

std::string commonPanelValue(const Sheet& sheet, std::string Panel::*field) {
    const auto& first = sheet.panels.front().*field;
    if (std::ranges::all_of(sheet.panels, [&](const Panel& panel) { return panel.*field == first; })) return first;
    return {};
}

Sheet inspectSheet(const ProviderCell& advertised, const fs::path& source, std::span<const fs::path> members,
                   InventoryRevision& revision, ResourceReservation& metadataMemory,
                   const ResourceManager* resources, std::stop_token stop) {
    Sheet sheet{advertised.title, {}};
    revision.cell.coverage.clear();
    unsigned decodedScale{};
    for (const auto& member : members) {
        checkStop(stop);
        if (extension(member) != ".kap") continue;
        auto panel = BsbChart::open(source / member, resources, stop);
        checkStop(stop);
        if (!panel) throw std::runtime_error("Cannot open KAP panel " + member.string());
        const auto& metadata = panel->metadata();
        const auto resolution = metadata.minimumProjectedMetresPerPixel;
        sheet.samplingFloor = std::min(sheet.samplingFloor.value_or(resolution), resolution);
        const auto bounds = projected(metadata.coverage.envelope);
        if (!validPanelBounds(bounds)) throw std::runtime_error("Invalid KAP panel bounds");
        auto sample = panel->readWindow(bounds, 24, 24, stop);
        checkStop(stop);
        if (!sample) throw std::runtime_error("Cannot sample KAP panel " + member.string());
        const auto& rgba = sample->raster.rgba;
        bool painted = false;
        for (std::size_t i = 3; i < rgba.size(); i += 4) painted |= rgba[i] != 0;
        if (!painted) throw std::runtime_error("KAP panel contains no visible pixels in its cutline");
        auto notice = metadata.notice;
        if (!metadata.noticeDate.empty()) {
            if (!notice.empty()) notice += " | ";
            notice += metadata.noticeDate;
        }
        const auto retainedBytes = sizeof(Panel) + sizeof(CoveragePolygon) + sizeof(Bounds) +
            metadata.coverage.wkb.size() + member.native().size() + metadata.chartNumber.size() + metadata.title.size() +
            metadata.edition.size() + metadata.revision.size() + metadata.editionDate.size() + notice.size() +
            metadata.noticeDate.size();
        if (!metadataMemory.tryGrow(retainedBytes)) {
            throw ResourcePressure("Raster chart metadata exceeds the preparation memory budget");
        }
        sheet.panels.push_back({member, bounds, metadata.compilationScale, metadata.chartNumber, metadata.title,
                                metadata.edition, metadata.revision, metadata.editionDate, std::move(notice),
                                metadata.noticeDate, metadata.depthUnits});
        decodedScale = std::max(decodedScale, metadata.compilationScale);
        if (revision.soundingDatum.empty()) revision.soundingDatum = metadata.soundingDatum;
        revision.cell.coverage.push_back(metadata.coverage.envelope);
        revision.polygons.push_back(metadata.coverage);
    }
    const auto assignCommon = [&](std::string Panel::*field, std::string& target) {
        if (auto value = commonPanelValue(sheet, field); !value.empty()) target = std::move(value);
    };
    assignCommon(&Panel::edition, revision.cell.edition);
    assignCommon(&Panel::revision, revision.cell.update);
    assignCommon(&Panel::publicationDate, revision.issueDate);
    assignCommon(&Panel::noticeDate, revision.updateDate);
    if (sheet.title.empty()) sheet.title = sheet.panels.front().title;
    if (decodedScale) revision.cell.compilationScale = decodedScale;
    if (revision.cell.compilationScale) revision.cell.usageBand = chartBandForScale(revision.cell.compilationScale);
    if (!advertised.coverage.empty() && std::ranges::none_of(sheet.panels, [&](const Panel& panel) {
        return std::ranges::any_of(advertised.coverage, [&](Bounds coverage) {
            return coverage.valid() && hasArea(intersect(panel.bounds, aligned(projected(coverage), panel.bounds.center().x)));
        });
    })) throw std::runtime_error("KAP panels do not overlap the advertised chart area");
    return sheet;
}

bool newerRasterRevision(const InventoryRevision& candidate, const Sheet& candidateSheet,
                        const InventoryRevision& current, const fs::path& cache, const ResourceManager* resources,
                        std::stop_token stop) {
    const DatasetGeneration currentGeneration(cache,
        {portablePathText(current.cell.source), current.cell.member, current.cell.fingerprint}, {}, stop);
    const auto currentSheet = readManifest(currentGeneration, resources, stop);
    const auto compare = [](const auto& candidate, const auto& current) {
        return candidate && current ? *candidate <=> *current : std::strong_ordering::equal;
    };
    // A sheet can have insets with different notice dates. The latest notice
    // on one inset alone cannot establish that a different sheet is newer.
    for (const auto order : {
        compare(number(candidate.cell.edition), number(current.cell.edition)),
        compare(bsbDate(commonPanelValue(candidateSheet, &Panel::publicationDate)),
                bsbDate(commonPanelValue(currentSheet, &Panel::publicationDate))),
        compare(bsbDate(candidate.updateDate), bsbDate(commonPanelValue(currentSheet, &Panel::noticeDate))),
        compare(number(candidate.cell.update), number(current.cell.update))}) {
        if (order != 0) return order > 0;
    }
    return false;
}

struct TileGrid {
    unsigned level;
    std::int64_t across;
    double span;

    [[nodiscard]] double metresPerPixel() const { return span / tilePixels; }
    [[nodiscard]] double edge(std::int64_t index) const { return std::fma(index, span, -0.5 * worldWidth); }
};

TileGrid tileGrid(unsigned level) {
    // Every level divides the world into an integer number of columns. This
    // keeps the same tile on either side of the antimeridian while providing
    // detail steps close to a single wheel tick.
    const auto across = static_cast<std::int64_t>(std::ceil(std::exp2(static_cast<double>(level) / levelsPerOctave)));
    return {level, across, worldWidth / across};
}

struct TileRange {
    std::int64_t west, south, east, north;
};

struct TileSize {
    unsigned horizontalGuard, bottomGuard, topGuard;

    [[nodiscard]] unsigned width() const { return tilePixels + 2 * horizontalGuard; }
    [[nodiscard]] unsigned height() const { return tilePixels + bottomGuard + topGuard; }
};

TileSize tileSize(const TileGrid& grid, std::int64_t row) {
    // The KAP reader accepts windows at most one world wide. A level-zero
    // tile already spans that width, with no neighboring column to sample.
    return {grid.across == 1 ? 0 : guardPixels, row == 0 ? 0 : guardPixels,
            row + 1 == grid.across ? 0 : guardPixels};
}

TileRange tileRange(const TileGrid& grid, Bounds area) {
    const auto coordinate = [&](double projected) { return (projected + 0.5 * worldWidth) / grid.span; };
    const auto low = [&](double projected) { return static_cast<std::int64_t>(std::floor(coordinate(projected))); };
    const auto high = [&](double projected) { return static_cast<std::int64_t>(std::ceil(coordinate(projected))); };
    const auto west = low(area.west);
    const auto south = std::clamp(low(area.south), std::int64_t{0}, grid.across - 1);
    return {west, south, std::max(west + 1, high(area.east)),
            std::clamp(high(area.north), south + 1, grid.across)};
}

std::vector<Bounds> sheetIntersections(Bounds sheet, Bounds viewport) {
    const auto nearest = aligned(sheet, viewport.center().x);
    std::vector<Bounds> areas;
    for (const double shift : {-worldWidth, 0.0, worldWidth}) {
        const auto overlap = intersect(viewport,
            {nearest.west + shift, nearest.south, nearest.east + shift, nearest.north});
        if (hasArea(overlap)) areas.push_back(overlap);
    }
    return areas;
}

struct RasterLayout {
    TileGrid grid;
    std::vector<std::pair<std::int64_t, std::int64_t>> tiles;
    Bounds covered;
};

std::optional<RasterLayout> fitLayout(TileGrid grid, std::span<const Bounds> areas, std::size_t remaining) {
    RasterLayout layout{grid, {}, {}};
    const auto maxTiles = remaining / minTileBytes;
    for (const auto area : areas) {
        const auto range = tileRange(grid, area);
        const auto columns = std::min(range.east - range.west, grid.across);
        const auto height = static_cast<std::size_t>(range.north - range.south);
        if (static_cast<std::size_t>(columns) > maxTiles / height) return {};
        for (auto y = range.south; y < range.north; ++y) {
            const auto size = tileSize(grid, y);
            const auto bytes = static_cast<std::size_t>(size.width()) * size.height() * 4 + tileOverhead;
            for (auto x = range.west; x < range.west + columns; ++x) {
                const auto column = (x % grid.across + grid.across) % grid.across;
                const auto tile = std::pair{column, y};
                if (std::ranges::find(layout.tiles, tile) != layout.tiles.end()) continue;
                if (bytes > remaining) return {};
                remaining -= bytes;
                layout.tiles.push_back(tile);
            }
        }
        layout.covered.merge({grid.edge(range.west), grid.edge(range.south),
                              grid.edge(range.east), grid.edge(range.north)});
        // Avoid rounding away the requested edge in the page containment test.
        layout.covered.merge(area);
    }
    return layout;
}

double rasterTargetScale(Bounds chartBounds, const ChartMeshRequest& request) {
    if (request.viewport && std::isfinite(request.viewport->metresPerPixel) && request.viewport->metresPerPixel > 0) {
        return request.viewport->metresPerPixel;
    }
    return std::max(chartBounds.east - chartBounds.west, chartBounds.north - chartBounds.south) / 1024;
}

bool fitsPannedViewport(TileGrid grid, Bounds sheet, Bounds viewport, std::size_t budget) {
    const auto sheetTiles = tileRange(grid, sheet);
    const auto maxTilesAcross = [&](double extent) {
        // A pan can expose partial tiles at both ends. Round conservatively
        // near grid multiples so projected coordinate roundoff cannot switch levels.
        constexpr double roundoff = 16 * std::numeric_limits<double>::epsilon() * worldWidth;
        return static_cast<std::int64_t>(std::min(static_cast<double>(grid.across),
            std::ceil((extent + roundoff) / grid.span) + 1));
    };
    const auto columns = std::min(sheetTiles.east - sheetTiles.west, maxTilesAcross(viewport.east - viewport.west));
    const auto rows = std::min(sheetTiles.north - sheetTiles.south, maxTilesAcross(viewport.north - viewport.south));
    const auto maxTileSize = tileSize(grid, grid.across / 2);
    const auto tileBytes = static_cast<std::size_t>(maxTileSize.width()) * maxTileSize.height() * 4 + tileOverhead;
    return static_cast<std::size_t>(columns) <= (budget / tileBytes) / static_cast<std::size_t>(rows);
}

std::optional<RasterLayout> chooseLayout(std::span<const Bounds> visible, Bounds sheet, std::optional<Bounds> viewport,
                                         std::size_t residentLimit, double target) {
    if (residentLimit < minTileBytes) return {};
    const auto layer = std::ceil(std::log2(worldWidth / (tilePixels * target)) * levelsPerOctave);
    auto level = static_cast<unsigned>(std::clamp(layer, 0.0, static_cast<double>(maxTileLevel)));
    // The visible tiles already include the unused part of each edge tile. Do
    // not delay publication to decode more tiles for possible future panning.
    const auto pageBytes = std::min(maxPageBytes, residentLimit);
    for (;;) {
        const auto grid = tileGrid(level);
        // Keep the sampling level stable while panning at the same zoom.
        // Decode only the tiles that actually intersect the current view.
        if (!viewport || fitsPannedViewport(grid, sheet, *viewport, pageBytes)) {
            if (auto layout = fitLayout(grid, visible, pageBytes)) return layout;
        } else {
            constexpr auto paddedEdge = tilePixels + 2 * guardPixels;
            constexpr auto paddedBytes = paddedEdge * paddedEdge * 4 + tileOverhead;
            // A tight budget can still show a viewport-sized image when
            // it cannot hold both partially visible tiles on each axis.
            if (pageBytes < 4 * paddedBytes) return {};
        }
        if (level == 0) return {};
        --level;
    }
}

void compositeRaster(Raster& background, const Raster& foreground, std::stop_token stop) {
    const auto rowBytes = static_cast<std::size_t>(foreground.width) * 4;
    for (std::size_t row = 0; row < foreground.rgba.size(); row += rowBytes) {
        checkStop(stop);
        for (std::size_t i = row; i < row + rowBytes; i += 4) {
            const auto* front = foreground.rgba.data() + i;
            auto* back = background.rgba.data() + i;
            const unsigned alpha = front[3];
            if (!alpha) continue;
            if (alpha == 255 || !back[3]) {
                std::copy_n(front, 4, back);
                continue;
            }
            const unsigned frontWeight = 255 * alpha;
            const unsigned backWeight = back[3] * (255 - alpha);
            const unsigned totalWeight = frontWeight + backWeight;
            for (unsigned channel = 0; channel < 3; ++channel) {
                back[channel] = static_cast<std::uint8_t>(
                    (front[channel] * frontWeight + back[channel] * backWeight + totalWeight / 2) / totalWeight);
            }
            back[3] = static_cast<std::uint8_t>((totalWeight + 127) / 255);
        }
    }
}

bool overlapsPanel(Bounds window, const Panel& panel) {
    return hasArea(intersect(window, aligned(panel.bounds, window.center().x)));
}

std::optional<BsbWindow> readRasterWindow(RasterTileCache& cache, const fs::path& source, Bounds bounds,
    unsigned width, unsigned height, std::span<const Panel* const> panels, std::stop_token stop,
    RasterScaling scaling = RasterScaling::original) {
    std::optional<BsbWindow> image;
    for (const auto* panel : panels) {
        if (!overlapsPanel(bounds, *panel)) continue;
        auto rendered = cache.readWindow(source / panel->member, bounds, width, height, stop, scaling);
        if (!rendered) {
            checkStop(stop);
            if (scaling != RasterScaling::original) return {};
            throw std::runtime_error("Could not prepare BSB raster window");
        }
        if (image) compositeRaster(image->raster, rendered->raster, stop);
        else image = std::move(rendered);
    }
    checkStop(stop);
    return image;
}

std::optional<BsbWindow> prepareSmallPage(RasterTileCache& cache, const fs::path& source, Bounds bounds,
    std::size_t residentLimit, double target, std::span<const Panel* const> panels, std::stop_token stop) {
    // A budget smaller than one cache tile can still hold a downsampled view.
    // Keep its pixels in memory without persisting a viewport-specific file.
    const auto pixels = residentLimit / 4;
    if (!pixels) throw ResourcePressure("No memory available for a raster chart window");
    const auto across = bounds.east - bounds.west;
    const auto down = bounds.north - bounds.south;
    const auto edge = std::min<std::size_t>(pixels, maxBsbWindowEdge);
    const auto resolution = std::max({target, std::max(across, down) / edge,
                                      std::sqrt(across * down / static_cast<double>(pixels))});
    const auto width = static_cast<unsigned>(std::clamp(across / resolution, 1.0, static_cast<double>(edge)));
    const auto height = static_cast<unsigned>(std::clamp(down / resolution, 1.0,
                                                        static_cast<double>(std::min(edge, pixels / width))));
    return readRasterWindow(cache, source, bounds, width, height, panels, stop);
}

std::shared_ptr<const ChartRasterTile> prepareTile(RasterTileCache& cache, const RasterTileKey& key,
    const TileGrid& grid, std::span<const Panel* const> panels, RasterPass pass, std::stop_token stop,
    bool* cacheMiss = nullptr) {
    const Bounds tile{grid.edge(key.x), grid.edge(key.y), grid.edge(key.x + 1),
                      key.y + 1 == grid.across ? 0.5 * worldWidth : grid.edge(key.y + 1)};
    const auto size = tileSize(grid, key.y);
    const auto pixel = grid.metresPerPixel();
    const Bounds padded{tile.west - pixel * size.horizontalGuard, tile.south - pixel * size.bottomGuard,
                        tile.east + pixel * size.horizontalGuard, tile.north + pixel * size.topGuard};
    if (std::ranges::none_of(panels, [&](const Panel* panel) { return overlapsPanel(padded, *panel); })) return {};
    if (auto ready = cache.lookup(key, tile, padded, size.width(), size.height(), stop, pass)) return ready;

    if (cacheMiss) {
        *cacheMiss = true;
        return {};
    }
    if ((pass == RasterPass::preview || pass == RasterPass::zoomPreview) &&
        key.scaling != RasterScaling::original) return {};
    checkStop(stop);
    auto image = readRasterWindow(cache, key.generation / "source", padded, size.width(), size.height(), panels, stop, key.scaling);
    if (!image) return {};
    auto ready = std::make_shared<ChartRasterTile>(ChartRasterTile{
        std::move(image->raster), tile, std::make_shared<ResourceReservation>(std::move(image->memory)),
        key.scaling != RasterScaling::original});
    return cache.remember(key, std::move(ready), pass, stop);
}

std::optional<Chart> buildChart(std::shared_ptr<const DatasetGeneration> generation, const InventoryRevision& revision,
    const Sheet& sheet, const ChartMeshRequest& request, std::uint64_t portrayalRevision,
    const ResourceManager* resources, std::stop_token stop, RasterTileCache* tileCache) {
    checkStop(stop);
    Chart chart;
    chart.name = sheet.title.empty() ? revision.cell.cell : sheet.title;
    chart.bounds = sheetBounds(sheet);
    chart.compilationScale = revision.cell.compilationScale;
    chart.usageBand = revision.cell.usageBand;
    chart.inventoryId = revision.identity;
    chart.sourcePackageVersion = revision.providerFingerprint;
    chart.portrayalRevision = portrayalRevision;
    chart.generation = generation;
    auto page = std::make_shared<ChartRasterPage>();
    chart.rasterPage = page;
    page->title = chart.name;
    page->producer = revision.producer;
    page->edition = revision.cell.edition;
    page->revision = revision.cell.update;
    page->publicationDate = revision.issueDate;
    page->notice = commonPanelValue(sheet, &Panel::notice);
    const bool peru = revision.cell.provider == ChartProvider::peru;
    const bool river = peru && (revision.cell.cell == "4101" || revision.cell.cell.starts_with("4101-") ||
                                revision.cell.cell.starts_with("5301-"));
    page->terms = river ? sehinavTermsUrl : chartProvider(revision.cell.provider).terms;
    if (request.metadataOnly && request.rasterPass != RasterPass::prepare) return chart;
    page->requestedMetresPerPixel = rasterTargetScale(chart.bounds, request);
    const auto required = request.viewport ? request.viewport->rasterRequired.value_or(request.viewport->required)
                                           : chart.bounds;
    const auto visible = hasArea(required) ? sheetIntersections(chart.bounds, required) : std::vector<Bounds>{};
    if (visible.empty()) {
        if (request.viewport) chart.meshPage = ChartMeshPage{required, true};
        return chart;
    }

    std::vector<const Panel*> panels;
    for (const auto& panel : sheet.panels) panels.push_back(&panel);
    std::ranges::sort(panels, [](const Panel* a, const Panel* b) {
        const auto rank = [](const Panel& p) {
            const auto scale = p.scale ? p.scale : std::numeric_limits<unsigned>::max();
            return std::tuple{scale, std::string_view(p.number), std::basic_string_view<std::filesystem::path::value_type>(p.member.native())};
        };
        return rank(*a) > rank(*b); // Composite finer publisher panels over smaller-scale panels.
    });
    Bounds visibleBounds;
    for (const auto part : visible) visibleBounds.merge(part);
    const auto viewCentre = visibleBounds.center();
    const Bounds centre{viewCentre.x, viewCentre.y, viewCentre.x, viewCentre.y};
    const auto focusOrder = panels | std::views::reverse;
    const auto focused = std::ranges::find_if(focusOrder, [&](const Panel* panel) {
        return aligned(panel->bounds, viewCentre.x).contains(centre);
    });
    const auto fallback = [&](const Panel* panel) {
        return std::ranges::any_of(visible, [&](Bounds part) { return overlapsPanel(part, *panel); });
    };
    const auto selected = focused == focusOrder.end() ? std::ranges::find_if(focusOrder, fallback) : focused;
    if (selected != focusOrder.end()) {
        const auto& panel = **selected;
        if (!panel.edition.empty()) page->edition = panel.edition;
        if (!panel.revision.empty()) page->revision = panel.revision;
        if (!panel.publicationDate.empty()) page->publicationDate = panel.publicationDate;
        page->notice = panel.notice;
        page->depthUnits = panel.depthUnits;
        page->panelScale = panel.scale;
    }

    const auto overhead = residentBytes(chart);
    const auto pageBudget = request.residentLimit - std::min(request.residentLimit, overhead);
    std::optional<RasterTileCache> localCache;
    if (!tileCache) tileCache = &localCache.emplace(fs::path{}, resources);
    if (sheet.samplingFloor) {
        page->minimumProjectedMetresPerPixel = *sheet.samplingFloor;
    } else if (sheet.panels.size() == 1) {
        // Older installations do not have this value. Borrow the reader so
        // the first tile can reuse its open KAP and scanline index.
        try {
            page->minimumProjectedMetresPerPixel = tileCache->minimumProjectedMetresPerPixel(
                generation->bundle() / "source" / sheet.panels.front().member, stop);
            checkStop(stop);
            writeSamplingFloor(*generation, page->minimumProjectedMetresPerPixel);
        } catch (const std::exception&) {
            checkStop(stop);
        }
    }
    // On overzoom, keep at least two prepared samples per source pixel and
    // let the GPU enlarge those stable tiles for successive zoom levels.
    const auto target = std::max(page->requestedMetresPerPixel, page->minimumProjectedMetresPerPixel);
    // At country scale a river sheet spans just a few pixels. Keep the
    // entire cutline at two samples per display pixel instead of retaining
    // one or more mostly transparent 258x258 tiles per sheet. Normal zoom
    // levels and explicit tile preparation still use the shared tile grid.
    const auto span = std::max(chart.bounds.east - chart.bounds.west, chart.bounds.north - chart.bounds.south);
    const bool compact = peru && panels.size() == 1 && request.viewport && span <= target * 64 &&
        request.rasterPass != RasterPass::prepare && request.rasterPass != RasterPass::readAhead;
    const auto layout = compact ? std::nullopt : chooseLayout(visible, chart.bounds,
        request.viewport ? std::optional{required} : std::nullopt, pageBudget, target);
    if (layout) {
        const auto& grid = layout->grid;
        const auto checkWork = [&] {
            checkStop(stop);
            if (request.rasterPass == RasterPass::readAhead && resources && resources->snapshot().pressured()) {
                throw ResourcePressure("Raster read-ahead paused");
            }
        };
        const auto originals = [&](const RasterLayout& level, bool cachedOnly) {
            page->tiles.clear();
            page->tiles.reserve(level.tiles.size());
            bool miss = false;
            for (const auto& [x, y] : level.tiles) {
                checkWork();
                const RasterTileKey key{generation->bundle(), level.grid.level, x, y};
                if (auto tile = prepareTile(*tileCache, key, level.grid, panels, request.rasterPass, stop,
                                            cachedOnly ? &miss : nullptr)) {
                    page->tiles.push_back(std::move(tile));
                }
                if (miss) return false;
            }
            page->metresPerPixel = level.grid.metresPerPixel();
            chart.meshPage = ChartMeshPage{level.covered, true};
            return true;
        };
        // Keep full-resolution hits on the fast path. For a new footprint
        // prefer an ingested overview, or build just the quarter-size preview.
        // A preview is always followed by a demand pass at the exact level.
        constexpr unsigned reductions[] = {levelsPerOctave, 2 * levelsPerOctave};
        const auto overview = [&](unsigned reduction) {
            return fitLayout(tileGrid(grid.level - reduction), visible, std::min(pageBudget, maxPageBytes));
        };
        const bool progressive = request.rasterPass == RasterPass::preview &&
            layout->tiles.size() > 4 && grid.level >= reductions[1];
        if (progressive && !originals(*layout, true)) {
            for (const auto reduction : reductions) {
                if (auto lower = overview(reduction); lower && lower->tiles.size() < layout->tiles.size() &&
                    originals(*lower, reduction != reductions[1]) && !page->tiles.empty()) return chart;
            }
            originals(*layout, false);
        } else if (!progressive) {
            originals(*layout, false);
        }
        // Never force a coarser level to fit a filter. The original set
        // doubles as a fallback under pressure and for extreme reductions.
        const auto bytes = residentBytes(chart);
        if (request.rasterScaling != RasterScaling::original && bytes <= request.residentLimit &&
            bytes - overhead <= request.residentLimit - bytes && !page->tiles.empty()) {
            std::vector<std::shared_ptr<const ChartRasterTile>> filtered;
            filtered.reserve(page->tiles.size());
            try {
                for (const auto& [x, y] : layout->tiles) {
                    checkWork();
                    const RasterTileKey key{generation->bundle(), grid.level, x, y, request.rasterScaling};
                    if (auto tile = prepareTile(*tileCache, key, grid, panels, request.rasterPass, stop)) {
                        filtered.push_back(std::move(tile));
                    }
                }
                if (filtered.size() == page->tiles.size()) page->filteredTiles = std::move(filtered);
            } catch (const ResourcePressure&) {
                if (request.rasterPass == RasterPass::readAhead) throw;
                // Keep full-resolution source tiles when refinement cannot fit.
            }
        }
        // Explicit ingest also primes two reduced original levels. Stream
        // one tile at a time under the same writer backpressure and quota.
        if (request.rasterPass == RasterPass::prepare) {
            for (const auto reduction : reductions) {
                if (grid.level < reduction) break;
                const auto lower = overview(reduction);
                if (!lower || lower->tiles.size() >= layout->tiles.size()) continue;
                for (const auto& [x, y] : lower->tiles) {
                    checkStop(stop);
                    const RasterTileKey key{generation->bundle(), lower->grid.level, x, y};
                    prepareTile(*tileCache, key, lower->grid, panels, request.rasterPass, stop);
                }
            }
        }
        checkStop(stop);
        return chart;
    }

    // Different viewport world copies can show opposite ends of a sheet. Put
    // their sampled bounds into one copy so the renderer can repeat the image.
    auto bounds = compact ? aligned(chart.bounds, required.center().x) : visible.front();
    if (!compact && visible.size() > 1) {
        Bounds sheetWindow;
        for (const auto part : visible) sheetWindow.merge(aligned(part, chart.bounds.center().x));
        bounds = aligned(sheetWindow, required.center().x);
    }
    chart.meshPage = ChartMeshPage{bounds, true};
    const auto resolution = compact ? target / 2 : target;
    if (auto image = prepareSmallPage(*tileCache, generation->bundle() / "source", bounds, pageBudget,
                                      resolution, panels, stop)) {
        page->raster = std::move(image->raster);
        page->metresPerPixel = std::max((bounds.east - bounds.west) / page->raster.width,
                                        (bounds.north - bounds.south) / page->raster.height);
        image->memory.reclassify(ResourceKind::completedResult);
        chart.managedMemory = std::make_shared<ResourceReservation>(std::move(image->memory));
    }
    return chart;
}

struct RasterInstallResult {
    std::optional<Chart> chart;
    bool installed{};
};

template<class Stage>
RasterInstallResult installRasterGeneration(const ProviderCell& cell, const fs::path& sourceName,
    std::uint64_t sourceBytes, std::string_view sourceFingerprint, const fs::path& cache, InventoryStore& inventory,
    const std::optional<InventoryRevision>& installed, const ChartMeshRequest& request, bool warmOnly,
    std::uint64_t portrayalRevision, const ResourceManager* resources, std::stop_token stop,
    RasterTileCache* tileCache, Stage stage) {
    if (!datasetGenerationFingerprint(sourceFingerprint)) throw std::invalid_argument("Invalid raster source fingerprint");
    const auto identity = cell.id();
    const auto fingerprint = fingerprintSources({}, stop,
        std::string(manifestVersion) + '\n' + identity + '\n' + std::string(sourceFingerprint));
    const auto reopen = [&](const InventoryRevision& previous) {
        return RasterInstallResult{loadPublishedRaster(previous, cache, request, warmOnly,
                                                        portrayalRevision, resources, stop, tileCache)};
    };
    if (installed && installed->cell.fingerprint == fingerprint) {
        auto result = reopen(*installed);
        if (result.chart) result.chart->sourcePackageVersion = cell.packageVersion;
        return result;
    }

    InventoryRevision revision;
    revision.identity = identity;
    revision.cell = cell.inventoryCell(cache);
    revision.cell.fingerprint = fingerprint;
    revision.producer = cell.producer.empty() ? chartProvider(cell.provider).producer : cell.producer.text();
    revision.issueDate = cell.issueDate;
    revision.providerFingerprint = cell.packageVersion;
    revision.standard = InventoryStandard::bsbKap;
    revision.horizontalCrs = HorizontalCrs::epsg4326;
    revision.sourceBytes = sourceBytes;
    revision.quality = CoverageQuality::cellPolygon;
    revision.status = InventoryStatus::prepared;

    const bool imported = isImportedBrazilRaster(revision);
    revision.cell.source = imported ? cache / generationDirectory / fingerprint / "source" : sourceName;
    auto generation = std::make_shared<DatasetGeneration>(cache,
        DatasetVersionRef{portablePathText(revision.cell.source), {}, fingerprint}, fs::path{}, stop);
    fs::create_directories(generation->bundle());
    const CacheLock lock(generation->bundle() / ".raster-install.lock", stop);
    const auto current = inventory.active("installed", identity, false);
    if (current && current->cell.fingerprint == fingerprint) return reopen(*current);
    const auto expectedPublication = installed ? installed->publication : 0;
    if ((current ? current->publication : 0) != expectedPublication) {
        throw std::runtime_error("A newer raster generation superseded " + identity);
    }
    const InventoryGenerationKey state{"installed", identity, fingerprint};
    if (!imported) inventory.recordState(state, {ActivationState::staged});
    try {
        const StagingDirectory temporary(generation->bundle());
        const auto target = generation->bundle() / "source";
        // A prior attempt may have published complete source files before its manifest.
        const bool needsCopy = !fs::is_directory(target);
        const auto source = needsCopy ? temporary.path / "source" : target;
        auto sourceDisk = ResourceReservation{};
        const auto members = stage(source, needsCopy, sourceDisk);
        auto metadataMemory = reserve(resources, ResourceKind::preparation, maxManifestBytes);
        const auto sheet = inspectSheet(cell, source, members, revision, metadataMemory, resources, stop);
        if (current && !current->generationManifest.empty() && (imported || isImportedBrazilRaster(*current)) &&
            !newerRasterRevision(revision, sheet, *current, cache, resources, stop)) {
            return reopen(*current);
        }

        if (imported) inventory.recordState(state, {ActivationState::staged});
        if (needsCopy) {
            // One batch syncs the directories shared by the members only once.
            std::vector<fs::path> staged;
            staged.reserve(members.size());
            for (const auto& member : members) staged.push_back(source / member);
            syncGenerationArtifacts(staged, cache, stop);
            checkStop(stop);
            fs::rename(source, target);
            syncGenerationArtifact(target / sheet.panels.front().member, cache);
        }
        // A new visible generation must produce its first page successfully
        // before publication. Headless imports validate sampled panels.
        auto result = warmOnly ? std::optional<Chart>{} :
            buildChart(generation, revision, sheet, request, portrayalRevision, resources, stop, tileCache);
        checkStop(stop);
        writeManifest(*generation, sheet, cache);
        revision.generationManifest = (generation->bundle() / manifestName).lexically_relative(cache);
        inventory.recordState(state, {SourceAvailability::local});
        inventory.recordState(state, {ActivationState::validated, {}, {}, revision.generationManifest});
        if (imported) inventory.recordState(state, {SourceFreshness::publisherCurrencyUnknown});
        if (!inventory.activateGeneration(revision, expectedPublication, stop)) {
            throw std::runtime_error("A newer raster generation superseded " + identity);
        }
        return {std::move(result), true};
    } catch (const std::exception& failure) {
        try {
            inventory.recordState(state, {ActivationState::failed, {}, failure.what()});
        } catch (const std::exception&) {
        }
        throw;
    }
}

void stageImportedMember(const fs::path& original, const fs::path& staged, bool linkSnapshotFiles,
                         ResourceReservation& disk) {
    if (linkSnapshotFiles) {
        // The snapshot is extracted into private staging in this cache. Link
        // its immutable bytes into the generation before removing staging.
        std::error_code error;
        fs::create_hard_link(original, staged, error);
        if (!error) return;
        if (error != std::errc::cross_device_link && error != std::errc::operation_not_supported &&
            error != std::errc::operation_not_permitted && error != std::errc::too_many_links) {
            throw fs::filesystem_error("Link snapshot chart into generation", original, staged, error);
        }
        if (!disk.tryGrow(fs::file_size(original))) {
            throw ResourcePressure("Raster chart exceeds the available disk budget");
        }
    }
    fs::copy_file(original, staged);
}

RasterInstallResult importRasterSheet(const BrazilRasterSheetInputs& sheet, const fs::path& cache,
    InventoryStore& inventory, const ResourceManager* resources, std::stop_token stop, bool linkSnapshotFiles) {
    ProviderCell cell;
    cell.provider = ChartProvider::brasil;
    cell.cell = sheet.chartNumber;
    cell.packageId = sheet.chartNumber;
    const auto package = providerPackagePath(cache, cell);
    fs::create_directories(package.parent_path());
    const CacheLock cellLock(providerCellLockPath(package, cell), stop);
    const auto installed = inventory.active("installed", cell.id(), false);

    std::vector<fs::path> files = sheet.files;
    std::ranges::sort(files, {}, &fs::path::filename);
    std::vector<fs::path> members;
    std::set<fs::path> unique;
    std::size_t panels{};
    std::uint64_t sourceBytes{};
    for (const auto& file : files) {
        checkStop(stop);
        const auto member = chartArchiveMemberPath(file.filename().generic_string());
        if (!member || member->has_parent_path() || !unique.insert(*member).second ||
            !fs::is_regular_file(fs::symlink_status(file))) {
            throw std::runtime_error("Invalid local raster member " + file.string());
        }
        const auto suffix = extension(*member);
        const auto size = fs::file_size(file);
        if ((suffix != ".kap" && suffix != ".bsb") || size == 0 || size > maxEncArchiveBytes ||
            (suffix == ".bsb" && size > 256 * 1024) || size > maxChartArchiveExpandedBytes - sourceBytes ||
            members.size() >= 256) {
            throw std::runtime_error("Invalid local raster member size or type for " + file.string());
        }
        if (suffix == ".kap" && ++panels > maxPanels) throw std::runtime_error("Too many panels in a raster sheet");
        sourceBytes += size;
        members.push_back(*member);
    }
    if (!panels) throw std::runtime_error("Raster sheet contains no KAP panel");

    const auto fingerprint = fingerprintSources(files, stop, importedVersionPrefix, cache);
    cell.packageVersion = std::string(importedVersionPrefix) + fingerprint;
    return installRasterGeneration(cell, package, sourceBytes, fingerprint, cache, inventory, installed,
        {}, true, 0, resources, stop, nullptr,
        [&](const fs::path& source, bool needsCopy, ResourceReservation& disk) {
            if (needsCopy) {
                disk = reserve(resources, ResourceKind::disk, linkSnapshotFiles ? 0 : sourceBytes);
                fs::create_directory(source);
            }
            std::vector<fs::path> copies;
            for (std::size_t i = 0; i < files.size(); ++i) {
                checkStop(stop);
                const auto copy = source / members[i];
                if (needsCopy) stageImportedMember(files[i], copy, linkSnapshotFiles, disk);
                copies.push_back(copy);
            }
            if (fingerprintSources(copies, stop, importedVersionPrefix) != fingerprint) {
                throw std::runtime_error("Local raster source changed during import");
            }
            return members;
        });
}

} // namespace

void validateRasterPackage(const fs::path& package, std::stop_token stop, const ResourceManager* resources) {
    const auto manifest = readChartArchiveManifest(package, stop, maxChartArchiveExpandedBytes, resources);
    static_cast<void>(packageMembers(manifest, stop));
}

std::optional<Chart> loadPublishedRaster(const InventoryRevision& revision, const fs::path& cache,
    const ChartMeshRequest& request, bool warmOnly, std::uint64_t portrayalRevision,
    const ResourceManager* resources, std::stop_token stop, RasterTileCache* tileCache) {
    if (revision.standard != InventoryStandard::bsbKap) throw std::invalid_argument("Expected a BSB/KAP generation");
    auto generation = std::make_shared<DatasetGeneration>(cache,
        DatasetVersionRef{portablePathText(revision.cell.source), revision.cell.member, revision.cell.fingerprint},
        fs::path{}, stop, std::ranges::count(packRoots(), cache) != 0);
    if (revision.generationManifest != (generation->bundle() / manifestName).lexically_relative(cache)) {
        throw std::runtime_error("Raster publication points outside its generation manifest");
    }
    const auto sheet = readManifest(*generation, resources, stop);
    checkStop(stop);
    if (warmOnly) return {};
    return buildChart(std::move(generation), revision, sheet, request, portrayalRevision, resources, stop, tileCache);
}

std::optional<Chart> loadRasterGeneration(const ProviderCell& cell, const fs::path& saved,
    std::string_view packageFingerprint, const fs::path& cache, InventoryStore& inventory,
    const std::optional<InventoryRevision>& installed, const ChartMeshRequest& request, bool warmOnly,
    std::uint64_t portrayalRevision, const ResourceManager* resources, std::stop_token stop, RasterTileCache* tileCache) {
    return installRasterGeneration(cell, saved, fs::file_size(saved), packageFingerprint, cache, inventory, installed,
        request, warmOnly, portrayalRevision, resources, stop, tileCache,
        [&](const fs::path& source, bool needsCopy, ResourceReservation&) {
            const auto manifest = readChartArchiveManifest(saved, stop, maxChartArchiveExpandedBytes, resources);
            auto members = packageMembers(manifest, stop);
            if (needsCopy) extractChartArchiveFiles(saved, manifest, source, members, stop, resources);
            if (fingerprintSources({saved}, stop, {}, cache) != packageFingerprint) {
                throw std::runtime_error("Raster package changed during preparation");
            }
            return members;
        }).chart;
}

bool isImportedBrazilRaster(const InventoryRevision& revision) {
    return revision.cell.provider == ChartProvider::brasil && revision.standard == InventoryStandard::bsbKap &&
        revision.providerFingerprint.starts_with(importedVersionPrefix);
}

static BrazilRasterImportSummary importBrazilRasterSheets(std::span<const BrazilRasterSheetInputs> sheets,
    const fs::path& cache, std::ostream& report, const ResourceManager* resources, std::stop_token stop,
    bool linkSnapshotFiles) {
    if (sheets.empty()) throw std::runtime_error("No Brazilian BSB/KAP sheets to import");
    fs::create_directories(cache);
    InventoryStore inventory(cache / "chart-inventory.sqlite");
    BrazilRasterImportSummary summary;
    for (const auto& sheet : sheets) {
        checkStop(stop);
        const auto id = "brasil:" + sheet.chartNumber;
        try {
            const auto result = importRasterSheet(sheet, cache, inventory, resources, stop, linkSnapshotFiles);
            const auto active = inventory.active("installed", id, false);
            if (!active) throw std::runtime_error("Raster generation could not be reopened");
            if (result.installed) ++summary.imported;
            else ++summary.retained;
            const auto known = [](const std::string& value) { return value.empty() ? "unknown" : value.c_str(); };
            report << id << " | " << (result.installed ? "installed" : "installed chart retained")
                << " | edition=" << known(active->cell.edition) << " | revision=" << known(active->cell.update)
                << " | edition date=" << known(active->issueDate) << " | notice date=" << known(active->updateDate)
                << '\n';
        } catch (const std::exception& failure) {
            checkStop(stop);
            const auto* systemError = dynamic_cast<const std::system_error*>(&failure);
            if (systemError && systemError->code() == std::errc::no_space_on_device) throw;
            ++summary.rejected;
            report << id << " | rejected | " << failure.what() << '\n';
        }
    }
    return summary;
}

BrazilRasterImportSummary importBrazilRasterCharts(std::span<const BrazilRasterSheetInputs> sheets,
    const fs::path& cache, std::ostream& report, const ResourceManager* resources, std::stop_token stop) {
    return importBrazilRasterSheets(sheets, cache, report, resources, stop, false);
}

BrazilRasterImportSummary importBrazilRasterSnapshot(const fs::path& cache, std::ostream& report,
    const ResourceManager* resources, std::stop_token stop, BrazilSnapshotScope scope) {
    const auto archive = downloadBrazilRasterSnapshot(cache, stop, resources);
    constexpr std::string_view stagingPrefix = ".snapshot-staging-";
    const auto directory = archive.parent_path();
    const CacheLock importLock(directory / ".snapshot-import.lock", stop);
    for (const auto& entry : fs::directory_iterator(directory)) {
        checkStop(stop);
        if (entry.path().filename().generic_string().starts_with(stagingPrefix) &&
            fs::is_directory(entry.symlink_status())) {
            fs::remove_all(entry.path());
        }
    }
    const StagingDirectory temporary(directory, stagingPrefix);
    const auto charts = temporary.path / "charts";
    extractBrazilRasterSnapshot(archive, charts, stop, resources);
    auto sheets = discoverBrazilRasterSheets(charts, stop);
    if (scope == BrazilSnapshotScope::indexed) {
        // The digest-pinned archive also contains sheets without a supported
        // horizontal datum. Use the same member index as on-demand loading.
        std::erase_if(sheets, [&](const auto& sheet) {
            checkStop(stop);
            if (brazilRasterSnapshotSheetBytes(sheet.chartNumber)) return false;
            report << "brasil:" << sheet.chartNumber << " | outside supported snapshot index\n";
            return true;
        });
    }
    return importBrazilRasterSheets(sheets, cache, report, resources, stop, true);
}

void installBrazilRasterSnapshotSheet(const fs::path& cache, std::string_view chartNumber,
    const ResourceManager* resources, std::stop_token stop, bool offline) {
    const auto bytes = brazilRasterSnapshotSheetBytes(chartNumber);
    if (!bytes) throw std::runtime_error("Brazil raster snapshot has no sheet " + std::string(chartNumber));
    const auto directory = brazilRasterSnapshotPath(cache).parent_path();
    fs::create_directories(directory);
    const CacheLock lock(directory / (std::string(chartNumber) + ".snapshot-sheet.lock"), stop);
    InventoryStore inventory(cache / "chart-inventory.sqlite");
    const auto installed = [&] {
        const auto revision = inventory.active("installed", "brasil:" + std::string(chartNumber), false);
        return revision && !revision->generationManifest.empty() &&
            !revision->generationManifest.is_absolute() && fs::is_regular_file(cache / revision->generationManifest);
    };
    if (installed()) return;

    const auto disk = reserve(resources, ResourceKind::disk, static_cast<std::size_t>(bytes));
    const StagingDirectory temporary(directory, ".staging-brasil-");
    const auto sheet = extractBrazilRasterSnapshotSheet(cache, temporary.path / "chart", chartNumber, resources,
        stop, offline);
    static_cast<void>(importRasterSheet(sheet, cache, inventory, resources, stop, true));
    if (!installed()) throw std::runtime_error("Brazil raster snapshot sheet was not installed: " + sheet.chartNumber);
}

} // namespace chart
