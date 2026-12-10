/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/chart_inventory.hpp"
#include "charts/charts.hpp"
#include "downloader/enc_archive.hpp"
#include "enc/feature_model_gdal.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>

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

ChartInventoryCell probe(const fs::path& base, std::stop_token stop) {
    checkStop(stop);
    const auto standard = isS101Cell(base) ? EncStandard::s101 : EncStandard::s57;
    const auto dataset = openChartDataset(base, standard);
    const auto metadata = readChartMetadata(*dataset, base, standard);
    ChartInventoryCell cell;
    cell.cell = metadata.cell;
    cell.edition = metadata.edition;
    cell.update = metadata.update;
    cell.compilationScale = metadata.compilationScale;
    cell.usageBand = metadata.usageBand;
    if (auto* coverage = dataset->GetLayerByName(standard == EncStandard::s57 ? "M_COVR" : "DataCoverage")) {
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
    if (cell.coverage.empty()) {
        Bounds extent;
        // Some local cells omit data-coverage features. Use their feature extent.
        for (int index = 0; index < dataset->GetLayerCount(); ++index) {
            checkStop(stop);
            auto* layer = dataset->GetLayer(index);
            OGREnvelope bounds;
            if (layer && layer->GetGeomType() != wkbNone && layer->GetExtent(&bounds) == OGRERR_NONE) {
                extent.merge({bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY});
            }
        }
        appendCoverage(cell.coverage, extent);
    }
    if (cell.coverage.empty()) throw std::runtime_error("No geographic coverage in " + base.string());
    return cell;
}

} // namespace

std::string ChartInventoryCell::id() const {
    if (provider == ChartProvider::noaa) return cell;
    const auto local = source.generic_string();
    return "file:" + std::to_string(local.size()) + ':' + local + member;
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
                                           std::stop_token stop) {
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
            const auto fingerprint = encSourcesFingerprint(encSourceFiles({source, std::nullopt}), stop, {}, cacheDirectory);
            const auto root = fs::path("/vsizip/{" + source.string() + '}');
            for (std::size_t index = 0; index < bases.size(); ++index) {
                attempt([&] {
                    auto cell = probe(bases[index], stop);
                    cell.source = source;
                    cell.fingerprint = fingerprint;
                    if (archive) {
                        cell.member = bases[index].lexically_relative(root).generic_string();
                        cell.archiveIndex = index;
                    }
                    result.cells.push_back(std::move(cell));
                });
            }
        });
    }
    return result;
}

} // namespace chart
