/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/raster_generation.hpp"
#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "downloader/enc_archive.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/bsb_chart.hpp"
#include "util/cache_file.hpp"
#include "util/cache_lock.hpp"
#include "util/xxhash64.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <compare>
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

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view manifestVersion = "BBN-RASTER-1";
constexpr std::string_view manifestName = "raster.manifest";
constexpr std::string_view importedVersionPrefix = "local-raster:";
constexpr std::size_t maxManifestBytes = 512 * 1024;
constexpr std::size_t maxPanels = 64;
constexpr unsigned maxWindowEdge = 1536;
constexpr std::size_t maxWindowPixels = 2 * 1024 * 1024;

struct Panel {
    fs::path member;
    Bounds bounds;
    unsigned scale{};
    std::string number, title, edition, revision, publicationDate, notice, noticeDate;
};

struct Sheet {
    std::string title;
    std::vector<Panel> panels;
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
        if (!::mkdtemp(pattern.data())) {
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

Sheet readManifest(const DatasetGeneration& generation, const ResourceManager* resources) {
    const auto memory = reserve(resources, ResourceKind::preparation, 4 * maxManifestBytes);
    const auto data = readWholeFile(generation.bundle() / manifestName, maxManifestBytes);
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
        auto& panel = sheet.panels.emplace_back();
        std::string member;
        auto& b = panel.bounds;
        if (!(input >> std::quoted(member) >> b.west >> b.south >> b.east >> b.north >> panel.scale >>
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
            ' ' << b.north << ' ' << panel.scale << ' ' << std::quoted(panel.number) << ' ' <<
            std::quoted(panel.title) << ' ' << std::quoted(panel.edition) << ' ' << std::quoted(panel.revision) <<
            ' ' << std::quoted(panel.publicationDate) << ' ' << std::quoted(panel.notice) << '\n';
    }
    const auto content = std::move(out).str();
    if (content.size() > maxManifestBytes) throw std::runtime_error("Raster generation manifest exceeds size limit");
    const auto path = generation.bundle() / manifestName;
    publishFile(path, {bytes(std::span<const char>{content})}, true);
    syncGenerationArtifact(path, cache);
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
                                metadata.noticeDate});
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
        {current.cell.source.string(), current.cell.member, current.cell.fingerprint}, {}, stop);
    const auto currentSheet = readManifest(currentGeneration, resources);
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

struct Window {
    Bounds bounds;
    unsigned width{}, height{};
    double metresPerPixel{};
    double requestedMetresPerPixel{};
};

std::optional<Window> alignedWindow(Bounds bounds, const ChartPageRequest& viewport, std::size_t maxPixels) {
    const auto resolution = viewport.metresPerPixel;
    if (!hasArea(bounds) || !std::isfinite(resolution) || resolution <= 0 || !viewport.required.valid()) return {};
    // Align to physical framebuffer pixel edges for north-up views.
    // Without a framebuffer grid, use the required viewport rectangle.
    const auto origin = viewport.rasterGridOrigin.value_or(Point{viewport.required.west, viewport.required.north});
    double west = std::floor((bounds.west - origin.x) / resolution);
    double east = std::ceil((bounds.east - origin.x) / resolution);
    double south = std::floor((bounds.south - origin.y) / resolution);
    double north = std::ceil((bounds.north - origin.y) / resolution);
    // Transforming a grid index back to projected metres can round inwards.
    // Keep the page's coverage valid for both admission and viewport reuse.
    if (origin.x + west * resolution > bounds.west) --west;
    if (origin.x + east * resolution < bounds.east) ++east;
    if (origin.y + south * resolution > bounds.south) --south;
    if (origin.y + north * resolution < bounds.north) ++north;
    const double width = east - west, height = north - south;
    if (!(width >= 1 && height >= 1 && width <= maxWindowEdge && height <= maxWindowEdge &&
          width * height <= maxPixels)) return {};
    const Bounds grid{origin.x + west * resolution, origin.y + south * resolution,
                      origin.x + east * resolution, origin.y + north * resolution};
    if (!hasArea(grid) || grid.east - grid.west > worldWidth ||
        grid.south < -worldWidth / 2 || grid.north > worldWidth / 2) return {};
    return Window{grid, static_cast<unsigned>(width), static_cast<unsigned>(height), resolution, resolution};
}

Window chooseWindow(Bounds chartBounds, const ChartMeshRequest& request) {
    Window window{chartBounds};
    const auto residentPixels = std::min(maxWindowPixels, request.residentLimit / 4);
    if (request.viewport) {
        const auto& viewport = *request.viewport;
        const auto view = viewport.preferred.contains(viewport.required) ? viewport.preferred : viewport.required;
        const auto sheet = aligned(chartBounds, view.center().x);
        window.bounds = intersect(view, sheet);
        if (!hasArea(window.bounds)) return window;
        if (std::isfinite(viewport.metresPerPixel) && viewport.metresPerPixel > 0) {
            window.requestedMetresPerPixel = viewport.metresPerPixel;
            if (auto preferred = alignedWindow(window.bounds, viewport, residentPixels)) return *preferred;
            // Retain the display resolution before using memory for speculative panning.
            const auto required = intersect(viewport.required, sheet);
            if (auto visible = alignedWindow(required, viewport, residentPixels)) return *visible;
            if (hasArea(required)) window.bounds = required;
        }
    }
    if (!residentPixels) throw ResourcePressure("No memory available for a raster chart window");
    const auto across = window.bounds.east - window.bounds.west;
    const auto down = window.bounds.north - window.bounds.south;
    const auto edge = std::max(across, down);
    const auto maximumEdge = static_cast<double>(std::min<std::size_t>(maxWindowEdge, residentPixels));
    const auto requested = window.requestedMetresPerPixel > 0 ? window.requestedMetresPerPixel : edge / 1024;
    const auto sampleSize = std::max({requested, edge / maximumEdge,
        std::sqrt(across * down / static_cast<double>(residentPixels))});
    window.width = std::max(1U, static_cast<unsigned>(across / sampleSize));
    window.height = std::max(1U, static_cast<unsigned>(down / sampleSize));
    window.metresPerPixel = std::max(across / window.width, down / window.height);
    return window;
}

using WindowHeader = std::array<std::uint64_t, 8>;

WindowHeader windowHeader(const Window& window) {
    const auto& b = window.bounds;
    return {0x42424e5241535434, std::bit_cast<std::uint64_t>(b.west), std::bit_cast<std::uint64_t>(b.south),
            std::bit_cast<std::uint64_t>(b.east), std::bit_cast<std::uint64_t>(b.north), window.width, window.height, 0};
}

std::uint64_t digest(const Raster& raster) {
    Xxh64 hash;
    hash.add(raster.rgba.data(), raster.rgba.size());
    return hash.value();
}

std::optional<BsbWindow> readCachedWindow(const fs::path& path, const Window& window,
                                          const ResourceManager* resources) {
    std::ifstream input(path, std::ios::binary);
    WindowHeader header{};
    const auto expected = windowHeader(window);
    if (!input.read(reinterpret_cast<char*>(header.data()), sizeof(header)) ||
        !std::equal(header.begin(), std::prev(header.end()), expected.begin())) return {};
    const auto size = static_cast<std::size_t>(window.width) * window.height * 4;
    auto memory = reserve(resources, ResourceKind::decodedChart, size);
    Raster raster{window.bounds, window.width, window.height, std::vector<std::uint8_t>(size)};
    if (!input.read(reinterpret_cast<char*>(raster.rgba.data()), size) || input.peek() != EOF ||
        digest(raster) != header.back()) return {};
    return BsbWindow{std::move(memory), std::move(raster)};
}

std::optional<BsbWindow> prepareWindow(const DatasetGeneration& generation, const Window& window,
                                      std::span<const Panel* const> panels, const ResourceManager* resources,
                                      std::stop_token stop) {
    // Keep one replaceable decoded window per generation. The source and
    // manifest stay immutable and a cache miss can always be rebuilt offline.
    const auto path = generation.bundle() / "raster-window.cache";
    if (auto cached = readCachedWindow(path, window, resources)) return cached;
    std::optional<BsbWindow> composite;
    for (const auto* panel : panels) {
        auto chart = BsbChart::open(generation.bundle() / "source" / panel->member, resources, stop);
        if (!chart) return {};
        auto page = chart->readWindow(window.bounds, window.width, window.height, stop);
        if (!page) return {};
        if (!composite) {
            composite = std::move(page);
            continue;
        }
        for (std::size_t i = 0; i < page->raster.rgba.size(); i += 4) {
            const auto* foreground = page->raster.rgba.data() + i;
            auto* background = composite->raster.rgba.data() + i;
            const unsigned alpha = foreground[3];
            if (!alpha) continue;
            if (alpha == 255 || !background[3]) {
                std::copy_n(foreground, 4, background);
                continue;
            }
            // A partially covered edge still shows the panel underneath.
            const unsigned foregroundWeight = 255 * alpha;
            const unsigned backgroundWeight = background[3] * (255 - alpha);
            const unsigned totalWeight = foregroundWeight + backgroundWeight;
            for (unsigned channel = 0; channel < 3; ++channel) {
                background[channel] = static_cast<std::uint8_t>(
                    (foreground[channel] * foregroundWeight + background[channel] * backgroundWeight +
                     totalWeight / 2) / totalWeight);
            }
            background[3] = static_cast<std::uint8_t>((totalWeight + 127) / 255);
        }
    }
    checkStop(stop);
    if (composite) {
        try {
            auto header = windowHeader(window);
            header.back() = digest(composite->raster);
            const auto disk = reserve(resources, ResourceKind::disk, sizeof(header) + composite->raster.rgba.size());
            publishFile(path, {bytes(std::span<const std::uint64_t>{header}), composite->raster.rgba});
        } catch (const std::runtime_error&) {
            // An expendable page does not need to be written to display it.
        }
    }
    return composite;
}

std::optional<Chart> buildChart(std::shared_ptr<const DatasetGeneration> generation, const InventoryRevision& revision,
    const Sheet& sheet, const ChartMeshRequest& request, std::uint64_t portrayalRevision,
    const ResourceManager* resources, std::stop_token stop) {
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
    page->terms = chartProvider(revision.cell.provider).terms;
    if (request.metadataOnly) return chart;
    const auto window = chooseWindow(chart.bounds, request);
    page->metresPerPixel = window.metresPerPixel;
    page->requestedMetresPerPixel = window.requestedMetresPerPixel;
    if (!hasArea(window.bounds)) {
        if (request.viewport) chart.meshPage = ChartMeshPage{request.viewport->required, true};
        return chart;
    }
    chart.meshPage = ChartMeshPage{window.bounds, true};

    std::vector<const Panel*> panels;
    for (const auto& panel : sheet.panels) {
        if (hasArea(intersect(window.bounds, aligned(panel.bounds, window.bounds.center().x)))) panels.push_back(&panel);
    }
    std::ranges::sort(panels, [](const Panel* a, const Panel* b) {
        const auto rank = [](const Panel& p) {
            const auto scale = p.scale ? p.scale : std::numeric_limits<unsigned>::max();
            return std::tuple{scale, std::string_view(p.number), std::string_view(p.member.native())};
        };
        return rank(*a) > rank(*b); // Composite finer publisher panels over smaller-scale panels.
    });
    if (panels.empty()) return chart;
    auto windowData = prepareWindow(*generation, window, panels, resources, stop);
    if (!windowData) return {};
    const auto viewCentre = window.bounds.center();
    const Bounds centre{viewCentre.x, viewCentre.y, viewCentre.x, viewCentre.y};
    const auto focusOrder = panels | std::views::reverse;
    const auto focused = std::ranges::find_if(focusOrder, [&](const Panel* panel) {
        return aligned(panel->bounds, viewCentre.x).contains(centre);
    });
    const auto& panel = focused == focusOrder.end() ? *panels.back() : **focused;
    page->raster = std::move(windowData->raster);
    if (!panel.edition.empty()) page->edition = panel.edition;
    if (!panel.revision.empty()) page->revision = panel.revision;
    if (!panel.publicationDate.empty()) page->publicationDate = panel.publicationDate;
    page->notice = panel.notice;
    windowData->memory.reclassify(ResourceKind::completedResult);
    chart.managedMemory = std::make_shared<ResourceReservation>(std::move(windowData->memory));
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
    std::uint64_t portrayalRevision, const ResourceManager* resources, std::stop_token stop, Stage stage) {
    if (!datasetGenerationFingerprint(sourceFingerprint)) throw std::invalid_argument("Invalid raster source fingerprint");
    const auto identity = cell.id();
    const auto fingerprint = encSourcesFingerprint({}, stop,
        std::string(manifestVersion) + '\n' + identity + '\n' + std::string(sourceFingerprint));
    const auto reopen = [&](const InventoryRevision& previous) {
        return RasterInstallResult{loadPublishedRaster(previous, cache, request, warmOnly, portrayalRevision, resources, stop)};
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
    revision.producer = cell.producer.empty() ? std::string(chartProvider(cell.provider).producer) : cell.producer;
    revision.issueDate = cell.issueDate;
    revision.providerFingerprint = cell.packageVersion;
    revision.standard = "BSB/KAP";
    revision.horizontalCrs = "EPSG:4326";
    revision.sourceBytes = sourceBytes;
    revision.quality = CoverageQuality::cellPolygon;
    revision.status = InventoryStatus::prepared;

    const bool imported = isImportedBrazilRaster(revision);
    revision.cell.source = imported ? cache / generationDirectory / fingerprint / "source" : sourceName;
    auto generation = std::make_shared<DatasetGeneration>(cache,
        DatasetVersionRef{revision.cell.source.string(), {}, fingerprint}, fs::path{}, stop);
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
            for (const auto& member : members) {
                checkStop(stop);
                syncGenerationArtifact(source / member, cache);
            }
            fs::rename(source, target);
            syncGenerationArtifact(target / sheet.panels.front().member, cache);
        }
        // A new visible generation must produce its first page successfully
        // before publication. Headless imports validate sampled panels.
        auto result = warmOnly ? std::optional<Chart>{} :
            buildChart(generation, revision, sheet, request, portrayalRevision, resources, stop);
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
    const CacheLock cellLock(package.parent_path() / (cell.id() + ".cell.lock"), stop);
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

    const auto fingerprint = encSourcesFingerprint(files, stop, importedVersionPrefix, cache);
    cell.packageVersion = std::string(importedVersionPrefix) + fingerprint;
    return installRasterGeneration(cell, package, sourceBytes, fingerprint, cache, inventory, installed,
        {}, true, 0, resources, stop,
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
            if (encSourcesFingerprint(copies, stop, importedVersionPrefix) != fingerprint) {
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
    const ResourceManager* resources, std::stop_token stop) {
    if (revision.standard != "BSB/KAP") throw std::invalid_argument("Expected a BSB/KAP generation");
    auto generation = std::make_shared<DatasetGeneration>(cache,
        DatasetVersionRef{revision.cell.source.string(), revision.cell.member, revision.cell.fingerprint}, fs::path{}, stop);
    if (revision.generationManifest != (generation->bundle() / manifestName).lexically_relative(cache)) {
        throw std::runtime_error("Raster publication points outside its generation manifest");
    }
    const auto sheet = readManifest(*generation, resources);
    checkStop(stop);
    if (warmOnly) return {};
    return buildChart(std::move(generation), revision, sheet, request, portrayalRevision, resources, stop);
}

std::optional<Chart> loadRasterGeneration(const ProviderCell& cell, const fs::path& saved,
    std::string_view packageFingerprint, const fs::path& cache, InventoryStore& inventory,
    const std::optional<InventoryRevision>& installed, const ChartMeshRequest& request, bool warmOnly,
    std::uint64_t portrayalRevision, const ResourceManager* resources, std::stop_token stop) {
    return installRasterGeneration(cell, saved, fs::file_size(saved), packageFingerprint, cache, inventory, installed,
        request, warmOnly, portrayalRevision, resources, stop,
        [&](const fs::path& source, bool needsCopy, ResourceReservation&) {
            const auto manifest = readChartArchiveManifest(saved, stop, maxChartArchiveExpandedBytes, resources);
            auto members = packageMembers(manifest, stop);
            if (needsCopy) extractChartArchiveFiles(saved, manifest, source, members, stop, resources);
            if (encSourcesFingerprint({saved}, stop, {}, cache) != packageFingerprint) {
                throw std::runtime_error("Raster package changed during preparation");
            }
            return members;
        }).chart;
}

bool isImportedBrazilRaster(const InventoryRevision& revision) {
    return revision.cell.provider == ChartProvider::brasil && revision.standard == "BSB/KAP" &&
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
    const ResourceManager* resources, std::stop_token stop) {
    const auto archive = downloadBrazilRasterSnapshot(cache, stop);
    constexpr std::string_view stagingPrefix = ".snapshot-staging-";
    const auto directory = archive.parent_path();
    const CacheLock importLock(directory / ".snapshot-import.lock", stop);
    for (const auto& entry : fs::directory_iterator(directory)) {
        checkStop(stop);
        if (entry.path().filename().native().starts_with(stagingPrefix) &&
            fs::is_directory(entry.symlink_status())) {
            fs::remove_all(entry.path());
        }
    }
    const StagingDirectory temporary(directory, stagingPrefix);
    const auto charts = temporary.path / "charts";
    extractBrazilRasterSnapshot(archive, charts, stop);
    return importBrazilRasterSheets(discoverBrazilRasterSheets(charts, stop), cache, report, resources, stop, true);
}

} // namespace chart
