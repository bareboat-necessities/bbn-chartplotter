/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "cache/cache_paths.hpp"
#include "charts/chart_inventory.hpp"
#include "downloader/chart_provider.hpp"
#include "charts/charts.hpp"
#include "downloader/enc_archive.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/s57_slices.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_vsi.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <set>
#include <stdexcept>
#include <tuple>

namespace chart {
namespace {

namespace fs = std::filesystem;

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart inventory discovery canceled");
}

bool archiveInput(const fs::path& path) {
    auto extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char byte) { return std::tolower(byte); });
    return extension == ".zip";
}

class CoverageBounds : public OGRDefaultConstGeometryVisitor {
public:
    using OGRDefaultConstGeometryVisitor::visit;
    void visit(const OGRPoint* point) override {
        const double x = point->getX();
        const double y = point->getY();
        ordinary.include({x, y});
        wrapped.include({x < 0 ? x + 360.0 : x, y});
    }

    Bounds ordinary;
    Bounds wrapped;
};

void appendCoverage(std::vector<Bounds>& result, Bounds bounds) {
    if (!bounds.valid() || bounds.south < -90 || bounds.north > 90 || bounds.east - bounds.west > 360) return;
    constexpr double minSpan = 0.000001;
    if (bounds.east == bounds.west) { bounds.west -= minSpan; bounds.east += minSpan; }
    if (bounds.south == bounds.north) {
        bounds.south = std::max(-90.0, bounds.south - minSpan);
        bounds.north = std::min(90.0, bounds.north + minSpan);
    }
    result.push_back(bounds);
}

void appendCoverage(std::vector<Bounds>& result, const OGRGeometry& geometry) {
    if (wkbFlatten(geometry.getGeometryType()) == wkbMultiPolygon) {
        for (const auto* part : *geometry.toMultiPolygon()) appendCoverage(result, *part);
        return;
    }
    CoverageBounds bounds;
    geometry.accept(&bounds);
    const auto span = [](Bounds box) { return box.east - box.west; };
    appendCoverage(result, span(bounds.wrapped) < span(bounds.ordinary) ? bounds.wrapped : bounds.ordinary);
}

ChartInventoryCell inventoryCell(const DatasetMetadata& metadata) {
    ChartInventoryCell cell;
    cell.cell = metadata.cell;
    cell.edition = metadata.edition;
    cell.update = metadata.update;
    cell.compilationScale = metadata.compilationScale;
    cell.usageBand = metadata.usageBand;
    return cell;
}

void readCoverage(GDALDataset& dataset, EncStandard standard, ChartInventoryCell& cell, std::stop_token stop) {
    if (auto* coverage = dataset.GetLayerByName(standard == EncStandard::s57 ? "M_COVR" : "DataCoverage")) {
        for (PortrayalRecord feature(coverage->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(coverage->GetNextFeature())) {
            checkStop(stop);
            const auto category = feature->GetFieldIndex("CATCOV");
            if (standard == EncStandard::s57 && category >= 0 && feature->IsFieldSetAndNotNull(category) &&
                feature->GetFieldAsInteger(category) != 1) continue;
            if (const auto* geometry = feature->GetGeometryRef(); geometry && !geometry->IsEmpty()) {
                appendCoverage(cell.coverage, *geometry);
            }
            if (standard == EncStandard::s101 && cell.compilationScale == 0) {
                const int scale = feature->GetFieldIndex("optimumDisplayScale");
                if (scale >= 0 && feature->IsFieldSetAndNotNull(scale)) {
                    cell.compilationScale = std::max(0, feature->GetFieldAsInteger(scale));
                }
            }
        }
    }
}

void extendCoverage(GDALDataset& dataset, Bounds& extent, std::stop_token stop) {
    // Some local cells omit data-coverage features. Use their feature extent.
    for (int index = 0; index < dataset.GetLayerCount(); ++index) {
        checkStop(stop);
        auto* layer = dataset.GetLayer(index);
        OGREnvelope bounds;
        if (layer && layer->GetGeomType() != wkbNone && layer->GetExtent(&bounds) == OGRERR_NONE) {
            extent.merge({bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY});
        }
    }
}

ChartInventoryCell probeStock(const fs::path& base, EncStandard standard, std::stop_token stop) {
    const auto dataset = openChartDataset(base, standard);
    auto cell = inventoryCell(readChartMetadata(*dataset, base, standard));
    readCoverage(*dataset, standard, cell, stop);
    if (cell.coverage.empty()) {
        Bounds extent;
        extendCoverage(*dataset, extent, stop);
        appendCoverage(cell.coverage, extent);
    }
    if (cell.coverage.empty()) throw std::runtime_error("No geographic coverage in " + base.string());
    return cell;
}

constexpr std::size_t mebibyte = 1024 * 1024;

class InventoryAdmissionDeferred : public ResourcePressure {
public:
    using ResourcePressure::ResourcePressure;
};

} // namespace

std::optional<std::size_t> stockS57Cost(const fs::path& base, std::size_t budget, std::stop_token stop) {
    // Use the whole-cell reader only where the base and its updates fit the
    // preparation estimate, including the raw record index GDAL retains.
    constexpr std::size_t fixedBytes = 4 * mebibyte;
    constexpr std::size_t sourceMultiplier = 8;
    if (budget < fixedBytes) return {};
    auto estimate = fixedBytes;
    for (unsigned update = 0; update < 1000; ++update) {
        checkStop(stop);
        auto path = base;
        auto sequence = std::to_string(update);
        path.replace_extension("." + std::string(3 - sequence.size(), '0') + sequence);
        VSIStatBufL info;
        if (VSIStatL(chart::platform::narrow(path).c_str(), &info) != 0 || !VSI_ISREG(info.st_mode)) {
            if (!update) return {};
            break;
        }
        if (info.st_size <= 0 || static_cast<std::uint64_t>(info.st_size) > (budget - estimate) / sourceMultiplier) {
            return {};
        }
        estimate += static_cast<std::size_t>(info.st_size) * sourceMultiplier;
    }
    return estimate;
}

namespace {

ChartInventoryCell probe(const fs::path& base, const fs::path& cacheDirectory, std::stop_token stop,
                         const ResourceManager* resources, std::chrono::milliseconds admissionTimeout) {
    checkStop(stop);
    if (isS101Cell(base)) return probeStock(base, EncStandard::s101, stop);
    constexpr std::size_t defaultBudget = 24 * mebibyte;
    auto budget = defaultBudget;
    if (resources) {
        const auto available = resources->snapshot().budget;
        budget = std::min(available.temporaryBytes, available.cpuBytes);
        if (available.sharedBytes) budget = std::min(budget, available.sharedBytes);
    }
    const auto stock = stockS57Cost(base, budget, stop);
    constexpr std::size_t indexBytes = 2 * mebibyte;
    if (!stock && budget <= indexBytes) throw ResourcePressure("S-57 inventory preparation budget is too small");
    std::optional<ResourceReservation> reservation;
    if (resources) {
        // Discovery is needed for visible chart selection. The requested
        // size fits the configured limits, but other allocations may hold it.
        reservation = resources->reserve(ResourceKind::preparation, stock.value_or(budget), stop,
                                         Priority::visibleChart, admissionTimeout);
        checkStop(stop);
        if (!reservation) throw InventoryAdmissionDeferred("Cannot reserve S-57 inventory preparation memory");
    }
    if (stock) return probeStock(base, EncStandard::s57, stop);

    registerGdalDrivers();
    const auto workspace = cacheDirectory.empty() ? fs::temp_directory_path() : cacheDirectory;
    std::optional<ChartInventoryCell> result;
    Bounds extent;
    visitS57InventorySlices(base, workspace, budget - indexBytes, stop,
                            [&](const fs::path& slice, S57InventoryPass pass) {
        const auto dataset = openChartDataset(slice, EncStandard::s57);
        if (!result) result.emplace(inventoryCell(readChartMetadata(*dataset, base, EncStandard::s57)));
        if (pass == S57InventoryPass::coverage) readCoverage(*dataset, EncStandard::s57, *result, stop);
        else extendCoverage(*dataset, extent, stop);
        return !result->coverage.empty();
    });
    if (!result) throw std::runtime_error("No chart inventory metadata in " + base.string());
    if (result->coverage.empty()) appendCoverage(result->coverage, extent);
    if (result->coverage.empty()) throw std::runtime_error("No geographic coverage in " + base.string());
    return std::move(*result);
}

std::string sourceFingerprint(const fs::path& source, const fs::path& cacheDirectory, std::stop_token stop) {
    return encSourcesFingerprint(encSourceFiles({source, std::nullopt}), stop, {}, cacheDirectory);
}

ChartInventoryCell probeCandidate(const DeferredLocalChart& candidate, const fs::path& cacheDirectory,
                                  std::stop_token stop, const ResourceManager* resources,
                                  std::chrono::milliseconds admissionTimeout) {
    auto cell = probe(candidate.base, cacheDirectory, stop, resources, admissionTimeout);
    checkStop(stop);
    cell.source = candidate.source;
    cell.fingerprint = candidate.fingerprint;
    cell.member = candidate.member;
    cell.archiveIndex = candidate.archiveIndex;
    return cell;
}

} // namespace

bool ChartProviderSelection::includesCell(std::string_view id) const {
    // Mirror ChartInventoryCell::id(). In particular a local US*.000 is
    // independent of a NOAA download bearing the same cell name.
    const auto separator = id.find(':');
    if (separator == id.npos) return contains(ChartProvider::noaa);
    // Installed local generations use the length-prefixed path without "file:".
    if (id.starts_with("file:") || (separator && std::isdigit(static_cast<unsigned char>(id.front())))) {
        return contains(ChartProvider::local);
    }
    const auto provider = chartProviderById(id.substr(0, separator));
    return !provider || contains(*provider);
}

std::string ChartInventoryCell::id() const {
    if (provider == ChartProvider::noaa) return cell;
    if (provider != ChartProvider::local) return std::string(chartProvider(provider).id) + ':' + cell;
    const auto local = source.generic_string();
    return "file:" + std::to_string(local.size()) + ':' + local + member;
}

std::string installedLocalChartId(const std::filesystem::path& cacheDirectory, std::string_view key) {
    const auto separator = key.find(':');
    std::size_t size{};
    if (separator == 0 || separator == key.npos ||
        std::from_chars(key.data(), key.data() + separator, size).ptr != key.data() + separator ||
        size > key.size() - separator - 1) return {};
    const auto source = key.substr(separator + 1, size);
    const auto member = key.substr(separator + 1 + size);
    if (absolutePathText(source)) return "file:" + std::string(key);
    std::error_code error;
    const auto absolute = std::filesystem::absolute(cacheDirectory, error);
    if (error) return "file:" + std::string(key);
    const auto root = std::filesystem::weakly_canonical(absolute, error);
    if (error) return "file:" + std::string(key);
    const auto local = (root / std::filesystem::path(std::string(source)).make_preferred()).generic_string();
    return "file:" + std::to_string(local.size()) + ':' + local + std::string(member);
}

Bounds ChartInventory::projectedBounds() const {
    Bounds bounds;
    for (const auto& cell : cells) {
        for (auto box : cell.coverage) {
            if (bounds.valid()) {
                const auto shift = std::round((bounds.center().x / metersPerDegree - box.center().x) / 360) * 360;
                box.west += shift;
                box.east += shift;
            }
            bounds.include(mercator(box.west, box.south));
            bounds.include(mercator(box.east, box.north));
        }
    }
    return bounds;
}

std::vector<fs::path> listLocalChartInputs(const fs::path& input, std::stop_token stop) {
    const auto path = fs::canonical(input);
    const auto accepted = [](const fs::path& candidate) { return candidate.extension() == ".000" || archiveInput(candidate); };
    if (fs::is_regular_file(path) && accepted(path)) return {path};
    if (!fs::is_directory(path)) throw std::runtime_error("Expected an ENC .000 file, ZIP, or directory: " + path.string());

    std::set<fs::path> found;
    for (const auto& item : fs::recursive_directory_iterator(path)) {
        checkStop(stop);
        if (item.is_regular_file() && accepted(item.path())) found.insert(fs::canonical(item.path()));
    }
    if (found.empty()) throw std::runtime_error("No ENC .000 files or ZIPs in " + path.string());
    return {found.begin(), found.end()};
}

ChartInventory discoverLocalChartInventory(std::span<const fs::path> inputs, const fs::path& cacheDirectory,
                                           std::stop_token stop, const ResourceManager* resources) {
    ChartInventory result;
    const auto attempt = [&](const auto& work) {
        checkStop(stop);
        try { work(); }
        catch (const std::exception& failure) {
            checkStop(stop);
            result.errors.emplace_back(failure.what());
        }
    };
    std::set<fs::path> sources;
    for (const auto& input : inputs) {
        attempt([&] {
            const auto found = listLocalChartInputs(input, stop);
            sources.insert(found.begin(), found.end());
        });
    }
    for (const auto& source : sources) {
        attempt([&] {
            const auto archive = archiveInput(source);
            const auto bases = archive ? listEncArchiveCells(source, stop) : std::vector<fs::path>{source};
            const auto fingerprint = sourceFingerprint(source, cacheDirectory, stop);
            const auto root = fs::path("/vsizip/{" + source.string() + '}');
            for (std::size_t index = 0; index < bases.size(); ++index) {
                attempt([&] {
                    DeferredLocalChart candidate{source, bases[index], fingerprint, {}, {}};
                    if (archive) {
                        candidate.member = candidate.base.lexically_relative(root).generic_string();
                        candidate.archiveIndex = index;
                    }
                    try {
                        result.cells.push_back(probeCandidate(candidate, cacheDirectory, stop, resources,
                                                              std::chrono::milliseconds::zero()));
                    } catch (const InventoryAdmissionDeferred&) {
                        checkStop(stop);
                        result.deferred.push_back(std::move(candidate));
                    }
                });
            }
        });
    }
    return result;
}

InventoryRetry retryLocalChartInventory(ChartInventory& inventory, const fs::path& cacheDirectory,
                                        std::stop_token stop, const ResourceManager* resources) {
    checkStop(stop);
    if (inventory.deferred.empty()) return InventoryRetry::idle;
    const auto& candidate = inventory.deferred.front();
    try {
        if (sourceFingerprint(candidate.source, cacheDirectory, stop) != candidate.fingerprint) {
            throw std::runtime_error("ENC source changed during inventory discovery: " + candidate.source.string());
        }
        auto cell = probeCandidate(candidate, cacheDirectory, stop, resources, std::chrono::milliseconds(350));
        const auto key = [](const ChartInventoryCell& item) { return std::tie(item.source, item.archiveIndex); };
        const auto position = std::ranges::lower_bound(inventory.cells, key(cell), {}, key);
        inventory.cells.insert(position, std::move(cell));
        inventory.deferred.pop_front();
        return InventoryRetry::added;
    } catch (const InventoryAdmissionDeferred&) {
        checkStop(stop);
        inventory.deferred.push_back(std::move(inventory.deferred.front()));
        inventory.deferred.pop_front();
        return InventoryRetry::deferred;
    } catch (const std::exception& failure) {
        checkStop(stop);
        inventory.errors.emplace_back(failure.what());
        inventory.deferred.pop_front();
        return InventoryRetry::failed;
    }
}

} // namespace chart
