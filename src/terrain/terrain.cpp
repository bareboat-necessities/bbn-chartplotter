/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain.hpp"
#include "terrain/elevation_raster.hpp"
#include "terrain/enc_features.hpp"
#include "terrain/enc_land_sources.hpp"
#include "util/gdal_registration.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <cpl_error.h>
#include <gdal_alg.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>

namespace harbor {
namespace {

constexpr std::size_t maxGridNodes = 750'000;
constexpr std::size_t maxSamples = 1'000'000;
constexpr std::uint32_t invalidIndex = std::numeric_limits<std::uint32_t>::max();

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using Geometry = std::unique_ptr<OGRGeometry>;

struct DepthRange {
    std::optional<double> shallow;
    std::optional<double> deep;

    bool accepts(double depth) const {
        constexpr double rounding = 0.05;
        return (!shallow || depth >= *shallow - rounding) && (!deep || depth <= *deep + rounding);
    }

    double clamp(double depth) const {
        if (shallow) {
            depth = std::max(depth, *shallow);
        }
        if (deep) {
            depth = std::min(depth, *deep);
        }
        return depth;
    }
};

struct DepthArea {
    Geometry geometry;
    DepthRange depth;
    double area;
    bool dredged;
};

struct Bathymetry {
    std::vector<Geometry> coverage;
    std::vector<Geometry> exclusions;
    std::vector<Geometry> land;
    std::vector<DepthArea> depthAreas;
};

struct Sample {
    double x;
    double z;
    double value;
    bool spot;

    double axis(int axisIndex) const {
        return axisIndex == 0 ? x : z;
    }
};

struct Grid {
    double x0;
    double z0;
    double step;
    int width;
    int height;

    std::size_t size() const {
        return static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }

    std::size_t index(int column, int row) const {
        return static_cast<std::size_t>(row) * static_cast<std::size_t>(width) +
               static_cast<std::size_t>(column);
    }

    double x(int column) const { return x0 + column * step; }
    double z(int row) const { return z0 + row * step; }

    double xAt(std::size_t index) const {
        return x(static_cast<int>(index % static_cast<std::size_t>(width)));
    }

    double zAt(std::size_t index) const {
        return z(static_cast<int>(index / static_cast<std::size_t>(width)));
    }
};

enum class Material {
    uncharted,
    water,
    land,
};

float materialCode(Material material) {
    return materialCode(material == Material::land ? VertexMaterial::land : VertexMaterial::water);
}

struct Node {
    Material material = Material::uncharted;
    float y = 0.0F;
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("Terrain preparation stopped");
    }
}

template<class Visit>
void visitFeatures(GDALDataset& dataset, const char* name, Visit visit, std::stop_token stop = {}) {
    OGRLayer* layer = dataset.GetLayerByName(name);
    if (layer == nullptr) {
        return;
    }
    layer->ResetReading();
    CPLErrorReset();
    while (auto feature = Feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature)) {
        checkStop(stop);
        const OGRGeometry* geometry = feature->GetGeometryRef();
        if (geometry && !geometry->IsEmpty()) {
            visit(*feature, *geometry);
        }
    }
    if (CPLGetLastErrorType() >= CE_Failure) {
        throw std::runtime_error(std::string("Cannot read ENC layer ") + name + ": " + CPLGetLastErrorMsg());
    }
}

std::optional<double> field(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return std::nullopt;
    }
    const double value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) && std::abs(value) <= 12'000.0 ? std::optional(value) : std::nullopt;
}

Dataset openCell(const std::filesystem::path& cell) {
    constexpr std::array<const char*, 2> drivers{"S57", nullptr};
    constexpr std::array<const char*, 5> options{
        "UPDATES=APPLY", "SPLIT_MULTIPOINT=OFF", "PRESERVE_EMPTY_NUMBERS=OFF", "LIST_AS_STRING=OFF", nullptr
    };
    auto* dataset = static_cast<GDALDataset*>(GDALOpenEx(cell.c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                                         drivers.data(), options.data(), nullptr));
    if (!dataset) {
        throw std::runtime_error("Cannot open S-57 base cell " + cell.string() + ": " + CPLGetLastErrorMsg());
    }
    return Dataset(dataset, &GDALClose);
}

OGREnvelope geographicBounds(GDALDataset& dataset) {
    OGREnvelope bounds;
    visitFeatures(dataset, "M_COVR", [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        if (field(feature, "CATCOV") == 1.0) {
            OGREnvelope featureBounds;
            geometry.getEnvelope(&featureBounds);
            bounds.Merge(featureBounds);
        }
    });
    if (!bounds.IsInit()) {
        for (const char* name : {"DEPARE", "DRGARE", "LNDARE"}) {
            visitFeatures(dataset, name, [&](const OGRFeature&, const OGRGeometry& geometry) {
                OGREnvelope featureBounds;
                geometry.getEnvelope(&featureBounds);
                bounds.Merge(featureBounds);
            });
        }
    }
    if (!bounds.IsInit()) {
        throw std::runtime_error("ENC has no usable geographic coverage or depth areas");
    }
    return bounds;
}

Transform localProjection(const OGREnvelope& bounds) {
    double longitude = (bounds.MinX + bounds.MaxX) * 0.5;
    if (bounds.MaxX - bounds.MinX > 180.0) {
        longitude = std::remainder(longitude + 180.0, 360.0);
    }
    const double latitude = (bounds.MinY + bounds.MaxY) * 0.5;

    OGRSpatialReference source;
    OGRSpatialReference target;
    if (source.SetWellKnownGeogCS("WGS84") != OGRERR_NONE ||
        target.SetWellKnownGeogCS("WGS84") != OGRERR_NONE ||
        target.SetAE(latitude, longitude, 0.0, 0.0) != OGRERR_NONE) {
        throw std::runtime_error("Cannot define local metric projection");
    }
    source.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    target.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto projection = Transform(OGRCreateCoordinateTransformation(&source, &target),
                                &OCTDestroyCoordinateTransformation);
    if (!projection) {
        throw std::runtime_error("Cannot create local metric projection");
    }
    return projection;
}

Geometry project(const OGRGeometry& geometry, OGRCoordinateTransformation& projection) {
    Geometry projected(geometry.clone());
    if (projected->transform(&projection) != OGRERR_NONE) {
        throw std::runtime_error("Cannot project ENC geometry into local meters");
    }
    return projected;
}

bool isPolygonal(const OGRGeometry& geometry) {
    const auto type = wkbFlatten(geometry.getGeometryType());
    return type == wkbPolygon || type == wkbMultiPolygon;
}

Bathymetry readBathymetry(GDALDataset& dataset, OGRCoordinateTransformation& projection, std::stop_token stop) {
    Bathymetry result;
    visitFeatures(dataset, "M_COVR", [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        if (!isPolygonal(geometry)) {
            return;
        }
        const auto category = field(feature, "CATCOV");
        if (category == 1.0) {
            result.coverage.push_back(project(geometry, projection));
        } else if (category == 2.0) {
            result.exclusions.push_back(project(geometry, projection));
        }
    }, stop);
    visitFeatures(dataset, "UNSARE", [&](const OGRFeature&, const OGRGeometry& geometry) {
        if (isPolygonal(geometry)) {
            result.exclusions.push_back(project(geometry, projection));
        }
    }, stop);
    visitFeatures(dataset, "LNDARE", [&](const OGRFeature&, const OGRGeometry& geometry) {
        if (isPolygonal(geometry)) {
            result.land.push_back(project(geometry, projection));
        }
    }, stop);

    for (const char* name : {"DEPARE", "DRGARE"}) {
        const bool dredged = std::string_view(name) == "DRGARE";
        visitFeatures(dataset, name, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
            if (!isPolygonal(geometry)) {
                return;
            }
            DepthRange range{field(feature, "DRVAL1"), field(feature, "DRVAL2")};
            if (range.shallow && range.deep && *range.shallow > *range.deep) {
                range = {};
            }
            Geometry projected = project(geometry, projection);
            OGREnvelope bounds;
            projected->getEnvelope(&bounds);
            const double footprint = (bounds.MaxX - bounds.MinX) * (bounds.MaxY - bounds.MinY);
            result.depthAreas.push_back({std::move(projected), range, footprint, dredged});
        }, stop);
    }
    if (result.depthAreas.empty()) {
        throw std::runtime_error("ENC has no depth-area polygons (DEPARE or DRGARE)");
    }
    std::stable_sort(result.depthAreas.begin(), result.depthAreas.end(),
                     [](const DepthArea& lhs, const DepthArea& rhs) {
                         if (lhs.dredged != rhs.dredged) {
                             return !lhs.dredged;
                         }
                         return lhs.area > rhs.area;
                     });
    return result;
}

Grid createGrid(const Bathymetry& data, double step) {
    OGREnvelope bounds;
    const auto merge = [&](const OGRGeometry& geometry) {
        OGREnvelope featureBounds;
        geometry.getEnvelope(&featureBounds);
        bounds.Merge(featureBounds);
    };
    if (data.coverage.empty()) {
        for (const auto& item : data.depthAreas) {
            merge(*item.geometry);
        }
        for (const auto& land : data.land) {
            merge(*land);
        }
    } else {
        for (const auto& area : data.coverage) {
            merge(*area);
        }
    }

    const double columns = std::ceil((bounds.MaxX - bounds.MinX) / step) + 1.0;
    const double rows = std::ceil((bounds.MaxY - bounds.MinY) / step) + 1.0;
    if (columns < 2.0 || rows < 2.0 || !std::isfinite(columns * rows)) {
        throw std::runtime_error("ENC has degenerate projected coverage");
    }
    if (columns * rows > static_cast<double>(maxGridNodes)) {
        const auto suggested = static_cast<int>(std::min(maxGridMeters, std::ceil(
            step * std::sqrt((columns * rows) / static_cast<double>(maxGridNodes)) + 1.0)));
        throw std::runtime_error("Terrain grid exceeds 750,000 nodes. Increase --grid-m (try " +
                                 std::to_string(suggested) + " or use a smaller ENC cell).");
    }
    return {bounds.MinX, -bounds.MaxY, step, static_cast<int>(columns), static_cast<int>(rows)};
}

// GDAL's default polygon burn intersects edges with pixel-center scanlines.
// Between two consecutive scanlines only the first and last vertex of a run
// can belong to a crossing edge. Keep the original vertices on both ends.
class RasterRingFilter final : public OGRDefaultGeometryVisitor {
public:
    explicit RasterRingFilter(const Grid& grid) : grid_(grid) {}

    void visit(OGRLinearRing* ring) override {
        const int size = ring->getNumPoints();
        if (size < 64) return;
        OGRLinearRing reduced;
        const auto clockwise = ring->isClockwise();
        double previousBand = noBand;
        double lastBand = noBand;
        for (int i = 0; i < size; ++i) {
            const double x = ring->getX(i);
            const double y = ring->getY(i);
            const double row = (-y - grid_.z0) / grid_.step;
            // Retain points near a scanline, including exactly horizontal edges.
            // The margin also covers affine-transform and chunk-origin rounding.
            const double margin = 16 * std::numeric_limits<double>::epsilon() *
                (1.0 + (std::abs(y) + std::abs(grid_.z0)) / grid_.step);
            const double band = std::abs(row - std::round(row)) > margin ? std::floor(row) : noBand;
            if (band == lastBand && lastBand == previousBand) {
                reduced.setPoint(reduced.getNumPoints() - 1, x, y);
            } else {
                reduced.addPoint(x, y);
                previousBand = lastBand;
            }
            lastBand = band;
        }
        const int kept = reduced.getNumPoints();
        if (kept == size) return;

        // GDAL uses the ring direction for its horizontal boundary convention.
        if (kept >= 4 && reduced.isClockwise() == clockwise) *ring = reduced;
    }

private:
    static constexpr double noBand = std::numeric_limits<double>::quiet_NaN();
    const Grid& grid_;
};

class Rasterizer {
public:
    Rasterizer(const Grid& grid, std::stop_token stop)
        : grid_(grid), raster_(createRaster(grid), &GDALClose), stop_(stop) {}

    void clear(double value) {
        if (raster_->GetRasterBand(1)->Fill(value) != CE_None) {
            throw std::runtime_error("Cannot initialize terrain mask raster");
        }
    }

    void burn(std::vector<OGRGeometryH> shapes, std::span<double> values) {
        // Every GDAL call traverses the raster. Batch simplified islands with
        // their neighbours in draw order while bounding the live cloned geometry.
        constexpr std::size_t cloneBudget = 2U << 20;
        std::vector<Geometry> filtered;
        std::size_t clonedBytes = 0;
        std::size_t start = 0;
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            auto* geometry = OGRGeometry::FromHandle(shapes[i]);
            const auto bytes = geometry->WkbSize();
            if (bytes < 8192 || bytes > cloneBudget || geometry->Is3D() || geometry->IsMeasured()) continue;
            checkStop(stop_);
            if (clonedBytes + bytes > cloneBudget) {
                burnBatch(std::span(shapes).subspan(start, i - start), values.subspan(start, i - start));
                filtered.clear();
                clonedBytes = 0;
                start = i;
            }
            Geometry copy(geometry->clone());
            RasterRingFilter filter(grid_);
            copy->accept(&filter);
            if (copy->WkbSize() >= bytes) continue;
            shapes[i] = OGRGeometry::ToHandle(copy.get());
            filtered.push_back(std::move(copy));
            clonedBytes += bytes;
        }
        burnBatch(std::span(shapes).subspan(start), values.subspan(start));
    }

    void burn(const std::vector<Geometry>& geometries, double value) {
        std::vector<OGRGeometryH> shapes;
        shapes.reserve(geometries.size());
        for (const auto& geometry : geometries) {
            shapes.push_back(OGRGeometry::ToHandle(geometry.get()));
        }
        std::vector values(shapes.size(), value);
        burn(std::move(shapes), values);
    }

    std::vector<std::int32_t> read() {
        std::vector<std::int32_t> values(grid_.size());
        const auto result = raster_->GetRasterBand(1)->RasterIO(GF_Read, 0, 0, grid_.width, grid_.height,
            values.data(), grid_.width, grid_.height, GDT_Int32, 0, 0);
        if (result != CE_None) {
            throw std::runtime_error("Cannot read ENC terrain mask raster");
        }
        return values;
    }

private:
    void burnBatch(std::span<OGRGeometryH> shapes, std::span<double> values) {
        if (shapes.empty()) return;
        const int band = 1;
        const auto result = GDALRasterizeGeometries(raster_.get(), 1, &band, static_cast<int>(shapes.size()),
                                                     shapes.data(), nullptr, nullptr, values.data(),
                                                     nullptr, &continueUnlessStopped, &stop_);
        checkStop(stop_);
        if (result != CE_None) {
            throw std::runtime_error("Cannot rasterize ENC terrain mask: " + std::string(CPLGetLastErrorMsg()));
        }
    }

    static int CPL_STDCALL continueUnlessStopped(double, const char*, void* stop) {
        return !static_cast<const std::stop_token*>(stop)->stop_requested();
    }

    static GDALDataset* createRaster(const Grid& grid) {
        GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("MEM");
        if (!driver) {
            throw std::runtime_error("GDAL in-memory raster driver is unavailable");
        }
        Dataset dataset(driver->Create("", grid.width, grid.height, 1, GDT_Int32, nullptr), &GDALClose);
        if (!dataset) {
            throw std::runtime_error("Cannot allocate terrain mask raster");
        }
        double transform[]{grid.x0 - 0.5 * grid.step, grid.step, 0.0,
                           -grid.z0 + 0.5 * grid.step, 0.0, -grid.step};
        if (dataset->SetGeoTransform(transform) != CE_None) {
            throw std::runtime_error("Cannot georeference terrain mask raster");
        }
        return dataset.release();
    }

    Grid grid_;
    Dataset raster_;
    std::stop_token stop_;
};

struct Masks {
    std::vector<std::int32_t> cover;
    std::vector<std::int32_t> water;

    // Chebyshev distance to the closest non-water node, including the grid exterior.
    // Saturation only makes the visibility shortcut more conservative.
    std::vector<std::uint8_t> waterClearance;

    void indexWater(const Grid& grid, std::stop_token stop) {
        waterClearance.resize(grid.size());
        for (int direction : {1, -1}) {
            for (int j = 0; j < grid.height; ++j) {
                checkStop(stop);
                const int row = direction == 1 ? j : grid.height - 1 - j;
                for (int i = 0; i < grid.width; ++i) {
                    const int x = direction == 1 ? i : grid.width - 1 - i;
                    const auto index = grid.index(x, row);
                    if (!isWater(index)) continue;
                    auto& value = waterClearance[index];
                    if (x == 0 || x + 1 == grid.width || row == 0 || row + 1 == grid.height) {
                        value = 1;
                    } else {
                        const auto previous = grid.index(x, row - direction);
                        const int nearest = std::min({waterClearance[previous - 1], waterClearance[previous],
                            waterClearance[previous + 1], waterClearance[grid.index(x - direction, row)]});
                        const auto distance = static_cast<std::uint8_t>(std::min(nearest + 1, 255));
                        value = direction == 1 ? distance : std::min(value, distance);
                    }
                }
            }
        }
    }

    bool isWater(std::size_t index) const {
        return cover[index] == 1 && water[index] > 0;
    }

    bool isLand(std::size_t index) const { return cover[index] == 2; }
};

Masks rasterize(const Bathymetry& data, const Grid& grid, std::stop_token stop) {
    Rasterizer rasterizer(grid, stop);
    rasterizer.clear(data.coverage.empty() ? 1.0 : 0.0);
    rasterizer.burn(data.coverage, 1.0);
    rasterizer.burn(data.exclusions, 0.0);

    auto cover = rasterizer.read();
    if (!data.land.empty()) {
        rasterizer.clear(0.0);
        rasterizer.burn(data.land, 1.0);
        const auto land = rasterizer.read();
        for (std::size_t i = 0; i < cover.size(); ++i) {
            if (cover[i] == 1 && land[i] == 1) {
                cover[i] = 2;
            }
        }
    }

    rasterizer.clear(0.0);
    std::vector<OGRGeometryH> shapes;
    std::vector<double> values;
    shapes.reserve(data.depthAreas.size());
    values.reserve(data.depthAreas.size());
    for (const auto& area : data.depthAreas) {
        shapes.push_back(OGRGeometry::ToHandle(area.geometry.get()));
        values.push_back(static_cast<double>(values.size() + 1));
    }
    rasterizer.burn(std::move(shapes), values);
    Masks masks{std::move(cover), rasterizer.read(), {}};
    masks.indexWater(grid, stop);
    return masks;
}

void appendSample(std::vector<Sample>& samples, Sample sample) {
    if (!std::isfinite(sample.x) || !std::isfinite(sample.z) ||
        !std::isfinite(sample.value) || std::abs(sample.value) > 12'000.0) {
        return;
    }
    if (samples.size() == maxSamples) {
        throw std::runtime_error("ENC terrain sample limit exceeded. Increase --grid-m or use a smaller cell.");
    }
    samples.push_back(sample);
}

void sampleSoundings(const OGRGeometry& geometry, std::vector<Sample>& samples) {
    const auto type = wkbFlatten(geometry.getGeometryType());
    if (type == wkbPoint) {
        const OGRPoint& point = *geometry.toPoint();
        if (point.Is3D() && !point.IsEmpty()) {
            appendSample(samples, {point.getX(), -point.getY(), point.getZ(), true});
        }
    } else if (type == wkbMultiPoint) {
        for (const auto* point : *geometry.toMultiPoint()) {
            sampleSoundings(*point, samples);
        }
    }
}

void sampleContour(const OGRGeometry& geometry, double value, double spacing, std::vector<Sample>& samples) {
    const auto type = wkbFlatten(geometry.getGeometryType());
    if (type == wkbMultiLineString) {
        for (const auto* line : *geometry.toMultiLineString()) {
            sampleContour(*line, value, spacing, samples);
        }
        return;
    }
    if (type != wkbLineString || geometry.IsEmpty()) {
        return;
    }

    const auto& line = *geometry.toLineString();
    appendSample(samples, {line.getX(0), -line.getY(0), value, false});
    double nextSample = spacing;
    for (int i = 1; i < line.getNumPoints(); ++i) {
        const double x = line.getX(i - 1);
        const double z = -line.getY(i - 1);
        const double dx = line.getX(i) - x;
        const double dz = -line.getY(i) - z;
        const double distance = std::hypot(dx, dz);
        for (; nextSample <= distance; nextSample += spacing) {
            const double fraction = nextSample / distance;
            appendSample(samples, {x + fraction * dx, z + fraction * dz, value, false});
        }
        nextSample -= distance;
    }
    if (nextSample < spacing * 0.65) {
        const int end = line.getNumPoints() - 1;
        appendSample(samples, {line.getX(end), -line.getY(end), value, false});
    }
}

std::vector<Sample> readSamples(GDALDataset& dataset, OGRCoordinateTransformation& projection, double step,
                                std::stop_token stop) {
    std::vector<Sample> samples;
    visitFeatures(dataset, "SOUNDG", [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        const int quality = feature.GetFieldIndex("QUASOU");
        if (quality >= 0 && feature.IsFieldSetAndNotNull(quality)) {
            const auto* values = feature.GetFieldAsStringList(quality);
            for (; values && *values; ++values) {
                const std::string_view code = *values;
                if (code == "2" || code == "5") { // Depth unknown or no bottom found.
                    return;
                }
            }
        }
        sampleSoundings(*project(geometry, projection), samples);
    }, stop);
    visitFeatures(dataset, "DEPCNT", [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        if (const auto depth = field(feature, "VALDCO")) {
            sampleContour(*project(geometry, projection), *depth, step * 1.25, samples);
        }
    }, stop);
    return samples;
}

bool isElevationGeometry(const OGRGeometry& geometry) {
    switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbPoint:
        case wkbMultiPoint:
        case wkbLineString:
        case wkbMultiLineString:
            return true;
        default:
            return false;
    }
}

void sampleElevation(const OGRGeometry& geometry, double height, double spacing, std::vector<Sample>& samples) {
    switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbPoint: {
            const auto& point = *geometry.toPoint();
            if (!point.IsEmpty()) {
                appendSample(samples, {point.getX(), -point.getY(), height, true});
            }
            break;
        }
        case wkbMultiPoint:
            for (const auto* point : *geometry.toMultiPoint()) {
                sampleElevation(*point, height, spacing, samples);
            }
            break;
        default:
            sampleContour(geometry, height, spacing, samples);
            break;
    }
}

std::vector<Sample> readLandSamples(GDALDataset& dataset, OGRCoordinateTransformation& projection,
                                    double step, double offset, std::stop_token stop) {
    std::optional<double> chartDatum;
    std::optional<double> soundingDatum;
    if (auto* metadata = dataset.GetLayerByName("DSID")) {
        metadata->ResetReading();
        if (auto header = Feature(metadata->GetNextFeature(), &OGRFeature::DestroyFeature)) {
            chartDatum = field(*header, "DSPM_VDAT");
            soundingDatum = field(*header, "DSPM_SDAT");
        }
    }
    const double datumOffset = chartDatum && *chartDatum > 0.0 && chartDatum == soundingDatum ? 0.0 : offset;

    // A single offset only aligns measurements in the cell's default vertical datum.
    std::vector<Geometry> otherDatums;
    visitFeatures(dataset, "M_VDAT", [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        const auto datum = field(feature, "VERDAT");
        if (datum && datum != chartDatum && isPolygonal(geometry)) {
            otherDatums.emplace_back(geometry.clone());
        }
    }, stop);

    std::vector<Sample> samples;
    for (const auto name : naturalLandElevationLayers) {
        visitFeatures(dataset, name.data(), [&](const OGRFeature& feature, const OGRGeometry& geometry) {
            if (!isNaturalLandElevation(name, field(feature, "CATSLO"))) {
                return;
            }
            const auto height = field(feature, "ELEVAT");
            if (!height || !isElevationGeometry(geometry)) {
                return;
            }
            const auto datum = field(feature, "VERDAT");
            if (datum && datum != chartDatum) {
                return;
            }
            if (!datum && std::ranges::any_of(otherDatums, [&](const Geometry& area) {
                    return area->Intersects(&geometry) && !area->Touches(&geometry);
                })) {
                return;
            }
            sampleElevation(*project(geometry, projection), *height + datumOffset, step * 1.25, samples);
        }, stop);
    }
    return samples;
}

struct SurfaceAnchor {
    float x;
    float z;
    float y;
    Material material;
};

class ChartedSurface {
public:
    ChartedSurface(const Bathymetry& bathymetry, Material material) {
        for (const auto& region : bathymetry.coverage) {
            covered_.emplace_back(*region);
        }
        for (const auto& region : bathymetry.exclusions) {
            excluded_.emplace_back(*region);
        }
        for (const auto& region : bathymetry.land) {
            if (material == Material::land) {
                surface_.emplace_back(*region);
            } else {
                excluded_.emplace_back(*region);
            }
        }
        if (material == Material::water) {
            for (const auto& region : bathymetry.depthAreas) {
                surface_.emplace_back(*region.geometry);
            }
        }
    }

    bool contains(const Sample& sample) const {
        const OGRPoint point(sample.x, -sample.z);
        const auto intersects = [&point](const Region& region) { return region.intersects(point); };
        return std::ranges::any_of(surface_, intersects) &&
            (covered_.empty() || std::ranges::any_of(covered_, intersects)) &&
            std::ranges::none_of(excluded_, intersects);
    }

    bool contains(const OGRPolygon& patch) const {
        OGREnvelope bounds;
        patch.getEnvelope(&bounds);
        const auto contains = [&patch, &bounds](const Region& region) {
            return region.bounds.Contains(bounds) && region.contains(patch);
        };
        const auto intersects = [&patch, &bounds](const Region& region) {
            return region.bounds.Intersects(bounds) && region.intersects(patch);
        };
        return std::ranges::any_of(surface_, contains) &&
            (covered_.empty() || std::ranges::any_of(covered_, contains)) &&
            std::ranges::none_of(excluded_, intersects);
    }

private:
    // Each region is converted to GEOS once and indexed on first use, instead
    // of on every point and patch test.
    struct Region {
        explicit Region(const OGRGeometry& geometry)
            : shape(&geometry), prepared(OGRCreatePreparedGeometry(handle(geometry))) {
            geometry.getEnvelope(&bounds);
        }

        bool intersects(const OGRPoint& point) const {
            return point.getX() >= bounds.MinX && point.getX() <= bounds.MaxX &&
                point.getY() >= bounds.MinY && point.getY() <= bounds.MaxY &&
                (prepared ? OGRPreparedGeometryIntersects(prepared.get(), handle(point)) : shape->Intersects(&point));
        }

        bool intersects(const OGRGeometry& geometry) const {
            return prepared ? OGRPreparedGeometryIntersects(prepared.get(), handle(geometry)) : shape->Intersects(&geometry);
        }

        bool contains(const OGRGeometry& geometry) const {
            return prepared ? OGRPreparedGeometryContains(prepared.get(), handle(geometry)) : shape->Contains(&geometry);
        }

        // The C API takes mutable handles but does not modify the geometry.
        static OGRGeometryH handle(const OGRGeometry& geometry) {
            return OGRGeometry::ToHandle(const_cast<OGRGeometry*>(&geometry));
        }

        const OGRGeometry* shape;
        OGRPreparedGeometryUniquePtr prepared;
        OGREnvelope bounds;
    };

    std::vector<Region> covered_;
    std::vector<Region> excluded_;
    std::vector<Region> surface_;
};

std::vector<SurfaceAnchor> surfaceAnchors(const ChartedSurface& domain, std::span<const Sample> samples,
                                          Material material) {
    std::vector<SurfaceAnchor> anchors;
    for (const auto& sample : samples) {
        if (sample.spot && domain.contains(sample)) {
            const double y = material == Material::water ? -sample.value : sample.value;
            anchors.push_back({static_cast<float>(sample.x), static_cast<float>(sample.z),
                               static_cast<float>(y), material});
        }
    }
    std::sort(anchors.begin(), anchors.end(), [](const SurfaceAnchor& lhs, const SurfaceAnchor& rhs) {
        return std::tuple(lhs.x, lhs.z, -lhs.y) < std::tuple(rhs.x, rhs.z, -rhs.y);
    });
    const auto duplicate = [](const SurfaceAnchor& lhs, const SurfaceAnchor& rhs) {
        return lhs.x == rhs.x && lhs.z == rhs.z;
    };
    anchors.erase(std::unique(anchors.begin(), anchors.end(), duplicate), anchors.end());
    return anchors;
}

class SampleTree {
public:
    explicit SampleTree(std::vector<Sample> samples) : points_(std::move(samples)) {
        partition(points_.begin(), points_.end(), 0);
    }

    std::optional<double> depthAt(const Grid& grid, const Masks& masks, const DepthArea& area,
                                  int column, int row) const {
        const double radius = std::clamp(22.0 * grid.step, 200.0, 600.0);
        // Within this square, every cell along the segment to a sounding is water.
        // Leave one full cell between the shortcut and the first possibly dry node.
        const double clearance = (masks.waterClearance[grid.index(column, row)] - 1) * grid.step;
        if (const auto estimate = interpolate(grid, masks, area.depth, grid.x(column), grid.z(row),
                                              Material::water, radius, clearance * clearance)) {
            return area.depth.clamp(estimate->value);
        }
        if (area.depth.shallow && area.depth.deep) {
            return (*area.depth.shallow + *area.depth.deep) * 0.5;
        }
        if (area.dredged) {
            return area.depth.shallow;
        }
        return std::nullopt;
    }

    double elevationAt(const Grid& grid, const Masks& masks, double x, double z, double shoreDistance) const {
        const double radius = std::clamp(100.0 * grid.step, 900.0, 2500.0);
        const auto estimate = interpolate(grid, masks, {}, x, z, Material::land, radius);
        if (!estimate) {
            return 0.0;
        }
        // Use the charted coastline as a reference as well as the measured heights.
        // Fade toward the reference beyond the support of the land observations.
        const double t = std::sqrt(estimate->nearestSquared) / radius;
        const double coastWeight = std::isfinite(shoreDistance)
            ? (shoreDistance * shoreDistance) / (shoreDistance * shoreDistance + estimate->nearestSquared)
            : 1.0;
        return estimate->value * coastWeight * fadeAtRadius(t);
    }

private:
    static double fadeAtRadius(double ratio) {
        const double t = std::clamp(ratio, 0.0, 1.0);
        return 1.0 - t * t * (3.0 - 2.0 * t);
    }

    struct Estimate {
        double value;
        double nearestSquared;
    };

    struct Candidate {
        const Sample* sample;
        double distanceSquared;
    };

    static bool candidateOrder(const Candidate& lhs, const Candidate& rhs) {
        if (lhs.distanceSquared != rhs.distanceSquared) return lhs.distanceSquared < rhs.distanceSquared;
        if (lhs.sample->spot != rhs.sample->spot) return lhs.sample->spot;
        return lhs.sample < rhs.sample;
    }

    struct Candidates {
        Candidates(double radius, std::size_t size) : radiusSquared(radius), capacity(size) {}

        std::array<Candidate, 16> values;
        std::size_t count = 0;
        double radiusSquared;
        std::size_t capacity;

        auto end() { return values.begin() + static_cast<std::ptrdiff_t>(count); }

        double limit() const {
            return count == capacity ? values[capacity - 1].distanceSquared : radiusSquared;
        }

        void consider(const Sample& sample, double distanceSquared) {
            const Candidate candidate{&sample, distanceSquared};
            if (count == capacity && !candidateOrder(candidate, values[capacity - 1])) return;
            auto position = count == capacity ? count - 1 : count++;
            while (position && candidateOrder(candidate, values[position - 1])) {
                values[position] = values[position - 1];
                --position;
            }
            values[position] = candidate;
        }
    };

    std::optional<Estimate> interpolate(const Grid& grid, const Masks& masks, const DepthRange& range,
                                        double x, double z, Material material, double radius,
                                        double clearSquared = 0.0) const {
        const auto nearby = [&](auto first, auto last) -> std::optional<Estimate> {
            Candidates nearest(radius * radius, 8);
            search(first, last, 0, x, z, nearest);
            std::size_t used = 0;
            const auto value = average(grid, masks, x, z, material, radius, clearSquared, nearest, used);
            if (used == 8 || nearest.count < 8 || (value && value->nearestSquared == 0)) return value;
            // A shore or a no-data gap blocked a neighbor. Check the full original
            // pool for replacements, keeping the same distance and tie order.
            Candidates extended(radius * radius, 16);
            search(first, last, 0, x, z, extended);
            used = 0;
            return average(grid, masks, x, z, material, radius, clearSquared, extended, used);
        };
        if (range.shallow || range.deep) {
            const auto& accepted = acceptedBy(range);
            return nearby(accepted.begin(), accepted.end());
        }
        return nearby(points_.begin(), points_.end());
    }

    static std::optional<Estimate> average(const Grid& grid, const Masks& masks, double x, double z, Material material,
                                           double radius, double clearSquared, Candidates& nearest, std::size_t& used) {
        double weightedValue = 0.0;
        double totalWeight = 0.0;
        double nearestVisible = radius * radius;
        const double smoothing = 0.25 * grid.step;
        for (auto candidate = nearest.values.begin(); candidate != nearest.end() && used < 8; ++candidate) {
            if (candidate->distanceSquared < 1.0e-6) {
                return Estimate{candidate->sample->value, 0.0};
            }
            if (candidate->distanceSquared > clearSquared && !visible(grid, masks, x, z, *candidate, material)) {
                continue;
            }
            nearestVisible = std::min(nearestVisible, candidate->distanceSquared);
            const double importance = candidate->sample->spot ? 2.0 : 1.0;
            double weight = importance / (candidate->distanceSquared + smoothing * smoothing);
            if (material == Material::land) {
                weight *= fadeAtRadius(std::sqrt(candidate->distanceSquared) / radius);
            }
            weightedValue += candidate->sample->value * weight;
            totalWeight += weight;
            ++used;
        }
        if (totalWeight > 0.0) {
            return Estimate{weightedValue / totalWeight, nearestVisible};
        }
        return std::nullopt;
    }

    static const Sample& sampleOf(const Sample& sample) { return sample; }
    static const Sample& sampleOf(const Sample* sample) { return *sample; }

    template <class Iterator>
    static void partition(Iterator first, Iterator last, int axis) {
        if (last - first < 2) {
            return;
        }
        auto middle = first + (last - first) / 2;
        std::nth_element(first, middle, last, [axis](const auto& left, const auto& right) {
            const Sample& lhs = sampleOf(left);
            const Sample& rhs = sampleOf(right);
            return std::tuple(lhs.axis(axis), lhs.axis(1 - axis), !lhs.spot, lhs.value) <
                   std::tuple(rhs.axis(axis), rhs.axis(1 - axis), !rhs.spot, rhs.value);
        });
        partition(first, middle, 1 - axis);
        partition(middle + 1, last, 1 - axis);
    }

    // The samples a depth range accepts, in a tree of their own, so a search
    // never walks through the many nearby soundings of other depth areas.
    // They point into points_, so ties still resolve by the same order.
    // Each tree serves one cell's serial preparation.
    const std::vector<const Sample*>& acceptedBy(const DepthRange& range) const {
        const auto [entry, inserted] = accepted_.try_emplace(std::pair(range.shallow, range.deep));
        if (inserted) {
            for (const auto& sample : points_) {
                if (range.accepts(sample.value)) {
                    entry->second.push_back(&sample);
                }
            }
            partition(entry->second.begin(), entry->second.end(), 0);
        }
        return entry->second;
    }

    template <class Iterator>
    static void search(Iterator first, Iterator last, int axis, double x, double z, Candidates& nearest,
                       double crossDistanceSquared = 0.0) {
        // Scan small contiguous leaves. Visiting the near subtree first tightens
        // the search radius before considering the split node and farther points.
        if (last - first <= 12) {
            for (; first != last; ++first) {
                const Sample& sample = sampleOf(*first);
                const double dx = x - sample.x, dz = z - sample.z;
                const double distanceSquared = dx * dx + dz * dz;
                if (distanceSquared <= nearest.limit()) nearest.consider(sample, distanceSquared);
            }
            return;
        }
        const auto middle = first + (last - first) / 2;
        const Sample& sample = sampleOf(*middle);
        const double dx = x - sample.x, dz = z - sample.z;
        const double split = axis == 0 ? dx : dz;
        const auto nearFirst = split < 0 ? first : middle + 1;
        const auto nearLast = split < 0 ? middle : last;
        search(nearFirst, nearLast, 1 - axis, x, z, nearest);
        const double plane = split * split;
        if (plane + crossDistanceSquared <= nearest.limit()) {
            const double distanceSquared = dx * dx + dz * dz;
            if (distanceSquared <= nearest.limit()) nearest.consider(sample, distanceSquared);
            search(split < 0 ? middle + 1 : first, split < 0 ? last : middle, 1 - axis, x, z, nearest, plane);
        }
    }

    static bool visible(const Grid& grid, const Masks& masks, double x, double z, const Candidate& candidate,
                         Material material) {
        const int steps = static_cast<int>(std::ceil(2.0 * std::sqrt(candidate.distanceSquared) / grid.step));
        if (steps <= 1) {
            return true;
        }
        const auto& sample = *candidate.sample;
        const double startColumn = (x - grid.x0) / grid.step;
        const double startRow = (z - grid.z0) / grid.step;
        const double columnStep = (sample.x - x) / (grid.step * steps);
        const double rowStep = (sample.z - z) / (grid.step * steps);
        int lastColumn = static_cast<int>(std::floor(startColumn + 0.5));
        int lastRow = static_cast<int>(std::floor(startRow + 0.5));
        for (int step = 1; step < steps; ++step) {
            const int column = static_cast<int>(std::floor(startColumn + columnStep * step + 0.5));
            const int row = static_cast<int>(std::floor(startRow + rowStep * step + 0.5));
            if (column < 0 || row < 0 || column >= grid.width || row >= grid.height) {
                return false;
            }
            const auto index = grid.index(column, row);
            if (material == Material::land) {
                if (!masks.isLand(index) ||
                    (column != lastColumn && row != lastRow &&
                     !masks.isLand(grid.index(column, lastRow)) && !masks.isLand(grid.index(lastColumn, row)))) {
                    return false;
                }
                lastColumn = column;
                lastRow = row;
            } else if (!masks.isWater(index)) {
                return false;
            }
        }
        return true;
    }

    std::vector<Sample> points_;
    mutable std::map<std::pair<std::optional<double>, std::optional<double>>, std::vector<const Sample*>> accepted_;
};

std::vector<float> distanceToWater(const Grid& grid, const Masks& masks) {
    std::vector<float> distance(grid.size(), std::numeric_limits<float>::infinity());
    for (std::size_t i = 0; i < distance.size(); ++i) {
        if (masks.isWater(i)) {
            distance[i] = 0.0f;
        }
    }
    const auto cardinal = static_cast<float>(grid.step);
    const auto diagonal = static_cast<float>(grid.step * std::sqrt(2.0));
    for (const int direction : {1, -1}) {
        // Opposite passes propagate the nearby wet samples across the dry grid.
        for (int y = 0; y < grid.height; ++y) {
            const int row = direction > 0 ? y : grid.height - 1 - y;
            for (int x = 0; x < grid.width; ++x) {
                const int column = direction > 0 ? x : grid.width - 1 - x;
                const auto index = grid.index(column, row);
                if (!masks.isLand(index)) {
                    continue;
                }
                const auto relax = [&](int otherColumn, int otherRow, float cost) {
                    if (otherColumn >= 0 && otherColumn < grid.width && otherRow >= 0 && otherRow < grid.height) {
                        distance[index] = std::min(distance[index],
                            distance[grid.index(otherColumn, otherRow)] + cost);
                    }
                };
                relax(column - direction, row, cardinal);
                relax(column, row - direction, cardinal);
                relax(column - direction, row - direction, diagonal);
                relax(column + direction, row - direction, diagonal);
            }
        }
    }
    return distance;
}

// Each cell is one preparation job, so its rows run serially within the shared worker budget.
std::vector<Node> sampleGrid(const Bathymetry& data, const Grid& grid, const Masks& masks,
                             const SampleTree& samples, const SampleTree* elevations,
                             std::span<const float> rasterElevations, std::stop_token stop) {
    std::vector<Node> nodes(grid.size());
    const auto shoreDistances = elevations ? distanceToWater(grid, masks) : std::vector<float>{};
    for (int row = 0; row < grid.height; ++row) {
        checkStop(stop);
        for (int column = 0; column < grid.width; ++column) {
            const auto i = grid.index(column, row);
            if (masks.isLand(i)) {
                if (!rasterElevations.empty() && std::isfinite(rasterElevations[i])) {
                    nodes[i] = {Material::land, rasterElevations[i]};
                    continue;
                }
                const auto elevation = elevations ? elevations->elevationAt(
                    grid, masks, grid.x(column), grid.z(row), shoreDistances[i])
                                                  : 0.0;
                nodes[i] = {Material::land, static_cast<float>(elevation)};
            } else if (masks.isWater(i)) {
                const auto areaIndex = static_cast<std::size_t>(masks.water[i] - 1);
                const auto depth = samples.depthAt(grid, masks, data.depthAreas[areaIndex],
                                                   column, row);
                if (depth) {
                    nodes[i] = {Material::water, static_cast<float>(-*depth)};
                }
            }
        }
    }
    return nodes;
}

using Face = std::array<std::uint32_t, 3>;

template<class Visit>
void visitNeighborPatches(const Grid& grid, const SurfaceAnchor& anchor, Visit visit) {
    const int column = static_cast<int>(std::floor((anchor.x - grid.x0) / grid.step));
    const int row = static_cast<int>(std::floor((anchor.z - grid.z0) / grid.step));
    for (int z = std::max(0, row - 2); z <= std::min(grid.height - 2, row + 2); ++z) {
        for (int x = std::max(0, column - 2); x <= std::min(grid.width - 2, column + 2); ++x) {
            visit(static_cast<std::size_t>(z) * static_cast<std::size_t>(grid.width - 1) + static_cast<std::size_t>(x));
        }
    }
}

class AnchorMesh {
public:
    AnchorMesh(Mesh& mesh, const Grid& grid, std::span<const std::uint32_t> patchOffsets,
               const std::unordered_set<std::uint32_t>& coastVertices)
        : mesh_(mesh), grid_(grid), patchOffsets_(patchOffsets), coastVertices_(coastVertices) {}

    void insert(const SurfaceAnchor& sounding, const ChartedSurface& domain) {
        const auto neighborhood = surroundingPatches(sounding);
        std::optional<FaceLocation> containing;
        for (const auto patch : neighborhood.indices()) {
            if (!containing) {
                containing = containingFace(patch, sounding);
            }
        }
        if (!containing) {
            extendBoundary(neighborhood.indices(), sounding, domain);
            return;
        }

        const Face face = containing->face;
        for (const auto index : face) {
            auto& vertex = mesh_.vertices[index];
            if (vertex.x == sounding.x && vertex.z == sounding.z) {
                if (!coastVertices_.contains(index)) {
                    vertex.y = sounding.y;
                }
                return;
            }
        }

        for (std::size_t i = 0; i < face.size(); ++i) {
            const auto a = face[i];
            const auto b = face[(i + 1) % face.size()];
            if (side(a, b, sounding) == 0.0) {
                if (!(coastVertices_.contains(a) && coastVertices_.contains(b))) {
                    splitEdge(neighborhood.indices(), a, b, appendVertex(sounding));
                }
                return;
            }
        }

        auto& patch = editPatch(containing->patch);
        const auto center = appendVertex(sounding);
        patch[containing->index] = {face[0], face[1], center};
        patch.push_back({face[1], face[2], center});
        patch.push_back({face[2], face[0], center});
    }

    void replaceIndices() {
        if (changedPatches_.empty()) {
            return;
        }
        std::vector<std::uint32_t> indices;
        indices.reserve(mesh_.indices.size());
        for (std::size_t patch = 0; patch + 1 < patchOffsets_.size(); ++patch) {
            const auto edit = changedPatches_.find(patch);
            if (edit != changedPatches_.end()) {
                for (const auto& face : edit->second) {
                    indices.insert(indices.end(), face.begin(), face.end());
                }
            } else {
                indices.insert(indices.end(), mesh_.indices.begin() + patchOffsets_[patch],
                               mesh_.indices.begin() + patchOffsets_[patch + 1]);
            }
        }
        mesh_.indices.swap(indices);
    }

private:
    struct Neighborhood {
        std::array<std::size_t, 25> patches{};
        std::size_t size = 0;

        std::span<const std::size_t> indices() const { return {patches.data(), size}; }
    };

    struct FaceLocation {
        std::size_t patch;
        std::size_t index;
        Face face;
    };

    Neighborhood surroundingPatches(const SurfaceAnchor& sounding) const {
        Neighborhood neighborhood;
        visitNeighborPatches(grid_, sounding, [&](std::size_t patch) {
            neighborhood.patches[neighborhood.size++] = patch;
        });
        return neighborhood;
    }

    SurfaceAnchor position(std::uint32_t index) const {
        const auto& vertex = mesh_.vertices[index];
        return {vertex.x, vertex.z, vertex.y,
                vertex.material == materialCode(VertexMaterial::water) ? Material::water : Material::land};
    }

    static double side(const SurfaceAnchor& a, const SurfaceAnchor& b, const SurfaceAnchor& point) {
        const double x = a.x;
        const double z = a.z;
        return (b.z - z) * (point.x - x) - (b.x - x) * (point.z - z);
    }

    double side(std::uint32_t start, std::uint32_t end, const SurfaceAnchor& point) const {
        return side(position(start), position(end), point);
    }

    template<class Visit>
    bool visitFaces(std::size_t patch, Visit visit) const {
        const auto edit = changedPatches_.find(patch);
        if (edit != changedPatches_.end()) {
            for (std::size_t i = 0; i < edit->second.size(); ++i) {
                if (visit(i, edit->second[i])) {
                    return true;
                }
            }
        } else {
            std::size_t index = 0;
            for (auto i = patchOffsets_[patch]; i < patchOffsets_[patch + 1]; i += 3) {
                if (visit(index++, Face{mesh_.indices[i], mesh_.indices[i + 1], mesh_.indices[i + 2]})) {
                    return true;
                }
            }
        }
        return false;
    }

    std::optional<FaceLocation> containingFace(std::size_t patch, const SurfaceAnchor& sounding) const {
        std::optional<FaceLocation> result;
        visitFaces(patch, [&](std::size_t index, const Face& face) {
            if (mesh_.vertices[face[0]].material == materialCode(sounding.material) &&
                side(face[0], face[1], sounding) >= 0.0 &&
                side(face[1], face[2], sounding) >= 0.0 &&
                side(face[2], face[0], sounding) >= 0.0) {
                result = FaceLocation{patch, index, face};
                return true;
            }
            return false;
        });
        return result;
    }

    std::vector<Face>& editPatch(std::size_t patch) {
        auto [entry, inserted] = changedPatches_.try_emplace(patch);
        if (inserted) {
            for (auto i = patchOffsets_[patch]; i < patchOffsets_[patch + 1]; i += 3) {
                entry->second.push_back({mesh_.indices[i], mesh_.indices[i + 1], mesh_.indices[i + 2]});
            }
        }
        return entry->second;
    }

    std::uint32_t appendVertex(const SurfaceAnchor& sounding) {
        const auto index = static_cast<std::uint32_t>(mesh_.vertices.size());
        mesh_.vertices.push_back({sounding.x, sounding.y, sounding.z, 0, 0, 0, materialCode(sounding.material)});
        return index;
    }

    using PlanarFace = std::array<SurfaceAnchor, 3>;

    static bool separated(const PlanarFace& boundary, const PlanarFace& other) {
        for (std::size_t i = 0; i < boundary.size(); ++i) {
            if (std::ranges::all_of(other, [&](const SurfaceAnchor& point) {
                    return side(boundary[i], boundary[(i + 1) % boundary.size()], point) <= 0.0;
                })) {
                return true;
            }
        }
        return false;
    }

    static bool edgeContains(const SurfaceAnchor& a, const SurfaceAnchor& b, const SurfaceAnchor& point) {
        if (side(a, b, point) != 0.0) {
            return false;
        }
        const double x = point.x;
        const double z = point.z;
        return (x - a.x) * (x - b.x) + (z - a.z) * (z - b.z) < 0.0;
    }

    static bool compatible(const PlanarFace& patch, const PlanarFace& other) {
        if (!separated(patch, other) && !separated(other, patch)) {
            return false;
        }
        // The first edge is already present. On the two new edges and at the
        // new vertex, reject contacts that would create T-junctions.
        for (std::size_t i = 0; i < other.size(); ++i) {
            if (edgeContains(patch[1], patch[2], other[i]) ||
                edgeContains(patch[2], patch[0], other[i]) ||
                edgeContains(other[i], other[(i + 1) % other.size()], patch[2])) {
                return false;
            }
        }
        return true;
    }

    void extendBoundary(std::span<const std::size_t> patches, const SurfaceAnchor& sounding,
                        const ChartedSurface& domain) {
        struct Edge {
            std::uint32_t a;
            std::uint32_t b;
            std::size_t patch;
            int count;
        };
        std::unordered_map<std::uint64_t, Edge> edges;
        std::vector<PlanarFace> neighbors;
        for (const auto patch : patches) {
            visitFaces(patch, [&](std::size_t, const Face& face) {
                neighbors.push_back({position(face[0]), position(face[1]), position(face[2])});
                if (mesh_.vertices[face[0]].material == materialCode(sounding.material)) {
                    for (std::size_t i = 0; i < face.size(); ++i) {
                        const auto a = face[i];
                        const auto b = face[(i + 1) % face.size()];
                        const auto [lower, upper] = std::minmax(a, b);
                        const auto key = (static_cast<std::uint64_t>(lower) << 32) | upper;
                        auto [existing, inserted] = edges.try_emplace(key, Edge{a, b, patch, 0});
                        ++existing->second.count;
                    }
                }
                return false;
            });
        }

        // Raster sampling can leave a margin between the last grid row and the vector coverage
        // boundary. Extend only within the charted surface, without overlapping existing faces.
        const Edge* best = nullptr;
        double bestDistance = grid_.step;
        const double limit = grid_.step * 1.5;
        for (const auto& [key, edge] : edges) {
            if (edge.count != 1 || (coastVertices_.contains(edge.a) && coastVertices_.contains(edge.b))) {
                continue;
            }
            const auto a = position(edge.a);
            const auto b = position(edge.b);
            const double ax = a.x;
            const double az = a.z;
            const double bx = b.x;
            const double bz = b.z;
            const double outside = -side(a, b, sounding);
            if (outside <= 0.0 ||
                std::hypot(sounding.x - ax, sounding.z - az) > limit ||
                std::hypot(sounding.x - bx, sounding.z - bz) > limit) {
                continue;
            }
            const double distance = outside / std::hypot(bx - ax, bz - az);
            if (distance > bestDistance ||
                (distance == bestDistance && best &&
                 std::tuple(edge.a, edge.b) >= std::tuple(best->a, best->b))) {
                continue;
            }
            const PlanarFace triangle{b, a, sounding};
            if (!std::ranges::all_of(neighbors, [&](const PlanarFace& neighbor) {
                    return compatible(triangle, neighbor);
                })) {
                continue;
            }
            OGRLinearRing ring;
            for (const auto& point : triangle) {
                ring.addPoint(point.x, -point.z);
            }
            ring.closeRings();
            OGRPolygon polygon;
            polygon.addRing(&ring);
            if (domain.contains(polygon)) {
                best = &edge;
                bestDistance = distance;
            }
        }
        if (best) {
            editPatch(best->patch).push_back({best->b, best->a, appendVertex(sounding)});
        }
    }

    void splitEdge(std::span<const std::size_t> patches, std::uint32_t a, std::uint32_t b,
                   std::uint32_t mid) {
        struct EdgeLocation {
            FaceLocation face;
            std::size_t corner;
        };
        std::array<EdgeLocation, 2> incidences{};
        std::size_t count = 0;
        for (const auto patch : patches) {
            visitFaces(patch, [&](std::size_t i, const Face& face) {
                for (std::size_t j = 0; j < face.size(); ++j) {
                    const auto start = face[j];
                    const auto end = face[(j + 1) % face.size()];
                    if ((start == a && end == b) || (start == b && end == a)) {
                        incidences[count++] = {{patch, i, face}, j};
                        break;
                    }
                }
                return count == incidences.size();
            });
            if (count == incidences.size()) {
                break;
            }
        }
        for (const auto& incidence : std::span(incidences).first(count)) {
            const auto& [patch, i, face] = incidence.face;
            const auto j = incidence.corner;
            const auto start = face[j];
            const auto end = face[(j + 1) % face.size()];
            const auto opposite = face[(j + 2) % face.size()];
            auto& edit = editPatch(patch);
            edit[i] = {start, mid, opposite};
            edit.push_back({mid, end, opposite});
        }
    }

    Mesh& mesh_;
    Grid grid_;
    std::span<const std::uint32_t> patchOffsets_;
    const std::unordered_set<std::uint32_t>& coastVertices_;
    std::unordered_map<std::size_t, std::vector<Face>> changedPatches_;
};

class Surface {
public:
    Surface(const Grid& grid, std::span<const Node> nodes)
        : grid_(grid), nodes_(nodes), vertexIndices_(grid.size(), invalidIndex) {
        mesh_.vertices.reserve(grid.size());
        mesh_.indices.reserve(grid.size() * 6);
    }

    Mesh triangulate(std::span<const SurfaceAnchor> soundings, const ChartedSurface& water,
                     std::span<const SurfaceAnchor> elevations, const ChartedSurface* land, std::stop_token stop) {
        std::vector<bool> landNeeded;
        if (!land) {
            landNeeded.resize(grid_.size());
            for (const auto& sounding : soundings) {
                checkStop(stop);
                // A water anchor checks land triangles only within its neighborhood.
                visitNeighborPatches(grid_, sounding, [&](std::size_t patch) { landNeeded[patch] = true; });
            }
        }
        std::vector<std::uint32_t> patchOffsets;
        patchOffsets.reserve(grid_.size());
        for (int row = 0; row < grid_.height - 1; ++row) {
            checkStop(stop);
            for (int column = 0; column < grid_.width - 1; ++column) {
                const bool retainLand = land || landNeeded[patchOffsets.size()];
                patchOffsets.push_back(static_cast<std::uint32_t>(mesh_.indices.size()));
                const auto northwest = grid_.index(column, row);
                const auto northeast = grid_.index(column + 1, row);
                const auto southwest = grid_.index(column, row + 1);
                const auto southeast = grid_.index(column + 1, row + 1);
                triangle({northwest, southwest, northeast}, retainLand);
                triangle({northeast, southwest, southeast}, retainLand);
            }
        }
        if (!hasWater_) {
            throw std::runtime_error("No charted seabed survived terrain sampling. Try a finer --grid-m.");
        }
        patchOffsets.push_back(static_cast<std::uint32_t>(mesh_.indices.size()));
        if (!soundings.empty() || !elevations.empty()) {
            placeAnchors(soundings, water, elevations, land, patchOffsets, stop);
        }
        checkStop(stop);
        // The depth-raster builder consumes only positions and triangles.
        if (land) computeNormals();
        return std::move(mesh_);
    }

private:
    using Triangle = std::array<std::size_t, 3>;

    void placeAnchors(std::span<const SurfaceAnchor> soundings, const ChartedSurface& water,
                      std::span<const SurfaceAnchor> elevations, const ChartedSurface* land,
                      std::span<const std::uint32_t> patchOffsets, std::stop_token stop) {
        std::unordered_set<std::uint32_t> coastline;
        coastline.reserve(coastVertices_.size() * 2);
        for (const auto& edge : coastVertices_) {
            coastline.insert(edge.second[0]);
            coastline.insert(edge.second[1]);
        }
        AnchorMesh anchored(mesh_, grid_, patchOffsets, coastline);
        for (const auto& sounding : soundings) {
            checkStop(stop);
            anchored.insert(sounding, water);
        }
        if (land) {
            for (const auto& elevation : elevations) {
                checkStop(stop);
                anchored.insert(elevation, *land);
            }
        }
        anchored.replaceIndices();
    }

    std::uint32_t vertex(double x, float y, double z, Material material) {
        const auto index = static_cast<std::uint32_t>(mesh_.vertices.size());
        mesh_.vertices.push_back({static_cast<float>(x), y, static_cast<float>(z), 0, 0, 0, materialCode(material)});
        return index;
    }

    std::uint32_t nodeVertex(std::size_t node) {
        auto& vertexIndex = vertexIndices_[node];
        if (vertexIndex == invalidIndex) {
            vertexIndex = vertex(grid_.xAt(node), nodes_[node].y, grid_.zAt(node), nodes_[node].material);
        }
        return vertexIndex;
    }

    std::uint32_t coastVertex(std::size_t a, std::size_t b, Material material) {
        const auto [lower, upper] = std::minmax(a, b);
        const auto key = (static_cast<std::uint64_t>(lower) << 32) | static_cast<std::uint64_t>(upper);
        auto [edge, inserted] = coastVertices_.try_emplace(key);
        if (inserted) {
            const double x = (grid_.xAt(a) + grid_.xAt(b)) * 0.5;
            const double z = (grid_.zAt(a) + grid_.zAt(b)) * 0.5;
            edge->second = {vertex(x, 0.0F, z, Material::water), vertex(x, 0.0F, z, Material::land)};
        }
        return edge->second[material == Material::land ? 1 : 0];
    }

    void emit(std::uint32_t a, std::uint32_t b, std::uint32_t c, Material material) {
        mesh_.indices.insert(mesh_.indices.end(), {a, b, c});
        hasWater_ |= material == Material::water;
    }

    void clipCoast(const Triangle& corners, Material material) {
        std::array<std::uint32_t, 4> polygon{};
        std::size_t size = 0;
        auto previous = corners.back();
        for (const auto current : corners) {
            const bool previousInside = nodes_[previous].material == material;
            const bool currentInside = nodes_[current].material == material;
            if (previousInside != currentInside) {
                polygon[size++] = coastVertex(previous, current, material);
            }
            if (currentInside) {
                polygon[size++] = nodeVertex(current);
            }
            previous = current;
        }
        for (std::size_t i = 2; i < size; ++i) {
            emit(polygon[0], polygon[i - 1], polygon[i], material);
        }
    }

    void triangle(const Triangle& corners, bool retainLand) {
        const auto a = nodes_[corners[0]].material;
        const auto b = nodes_[corners[1]].material;
        const auto c = nodes_[corners[2]].material;
        if (a == Material::uncharted || b == Material::uncharted || c == Material::uncharted) {
            return;
        }
        if (a == b && a == c) {
            if (!retainLand && a == Material::land) return;
            const auto first = nodeVertex(corners[0]);
            const auto second = nodeVertex(corners[1]);
            const auto third = nodeVertex(corners[2]);
            emit(first, second, third, a);
        } else {
            clipCoast(corners, Material::water);
            if (retainLand) clipCoast(corners, Material::land);
        }
    }

    void computeNormals() {
        for (std::size_t i = 0; i < mesh_.indices.size(); i += 3) {
            auto& a = mesh_.vertices[mesh_.indices[i]];
            auto& b = mesh_.vertices[mesh_.indices[i + 1]];
            auto& c = mesh_.vertices[mesh_.indices[i + 2]];
            const double bx = b.x - static_cast<double>(a.x);
            const double by = b.y - static_cast<double>(a.y);
            const double bz = b.z - static_cast<double>(a.z);
            const double cx = c.x - static_cast<double>(a.x);
            const double cy = c.y - static_cast<double>(a.y);
            const double cz = c.z - static_cast<double>(a.z);
            const float nx = static_cast<float>(by * cz - bz * cy);
            const float ny = static_cast<float>(bz * cx - bx * cz);
            const float nz = static_cast<float>(bx * cy - by * cx);
            for (auto* target : {&a, &b, &c}) {
                target->nx += nx;
                target->ny += ny;
                target->nz += nz;
            }
        }
        for (auto& vertex : mesh_.vertices) {
            const float magnitude = std::hypot(vertex.nx, vertex.ny, vertex.nz);
            if (magnitude > 0.0F) {
                vertex.nx /= magnitude;
                vertex.ny /= magnitude;
                vertex.nz /= magnitude;
            } else {
                vertex.ny = 1.0F;
            }
        }
    }

    Grid grid_;
    std::span<const Node> nodes_;
    std::vector<std::uint32_t> vertexIndices_;
    std::unordered_map<std::uint64_t, std::array<std::uint32_t, 2>> coastVertices_;
    Mesh mesh_;
    bool hasWater_ = false;
};

} // namespace

namespace {

void validateTerrainSpacing(double gridMeters, double elevationOffsetMeters) {
    if (!std::isfinite(gridMeters) || gridMeters < minGridMeters || gridMeters > maxGridMeters) {
        throw std::runtime_error("Terrain grid spacing must be between 2 and 500 meters");
    }
    if (!std::isfinite(elevationOffsetMeters)) {
        throw std::runtime_error("Elevation datum offset must be a finite number of meters");
    }
}

Mesh build(GDALDataset& dataset, double gridMeters, double elevationOffsetMeters,
           std::span<const ElevationRaster> rasters, bool waterOnly, std::stop_token stop) {
    const auto projection = localProjection(geographicBounds(dataset));
    const auto bathymetry = readBathymetry(dataset, *projection, stop);
    const auto grid = createGrid(bathymetry, gridMeters);
    const auto masks = rasterize(bathymetry, grid, stop);
    auto samplesRead = readSamples(dataset, *projection, gridMeters, stop);
    const ChartedSurface water(bathymetry, Material::water);
    const auto soundings = surfaceAnchors(water, samplesRead, Material::water);
    const SampleTree samples(std::move(samplesRead));

    std::optional<ChartedSurface> land;
    std::vector<SurfaceAnchor> elevationAnchors;
    std::optional<SampleTree> elevations;
    if (!waterOnly) {
        land.emplace(bathymetry, Material::land);
        // Land heights shape only land nodes, anchors and triangles.
        auto elevationSamples = readLandSamples(dataset, *projection, gridMeters, elevationOffsetMeters, stop);
        std::erase_if(elevationSamples, [&](const Sample& sample) { return !land->contains(sample); });
        elevationAnchors = surfaceAnchors(*land, elevationSamples, Material::land);
        if (!elevationSamples.empty()) elevations.emplace(std::move(elevationSamples));
    }

    std::vector<float> rasterElevations;
    if (!rasters.empty()) {
        const auto* sceneSrs = projection->GetTargetCS();
        if (!sceneSrs) {
            throw std::runtime_error("Cannot determine the projection for land elevation rasters");
        }
        rasterElevations = sampleElevationRasters(rasters, *sceneSrs, grid.x0, grid.z0,
                                                   grid.step, grid.width, grid.height, stop);
        checkStop(stop);
        if (rasterElevations.size() != grid.size()) {
            throw std::runtime_error("Land elevation raster did not produce the expected terrain grid");
        }
    }
    checkStop(stop);
    const auto nodes = sampleGrid(bathymetry, grid, masks, samples, elevations ? &*elevations : nullptr,
                                  rasterElevations, stop);
    auto mesh = Surface(grid, nodes).triangulate(soundings, water, elevationAnchors, land ? &*land : nullptr, stop);
    if (!waterOnly) appendChartFeatures(dataset, *projection, mesh, gridMeters, elevationOffsetMeters, stop);
    return mesh;
}

} // namespace

Mesh buildTerrain(const std::filesystem::path& cell, double gridMeters, double elevationOffsetMeters,
                  std::span<const ElevationRaster> rasters, std::stop_token stop) {
    validateTerrainSpacing(gridMeters, elevationOffsetMeters);
    chart::registerGdalDrivers();
    const auto dataset = openCell(cell);
    return build(*dataset, gridMeters, elevationOffsetMeters, rasters, false, stop);
}

Mesh buildChartedWater(GDALDataset& cell, double gridMeters, std::stop_token stop) {
    validateTerrainSpacing(gridMeters, 0.0);
    return build(cell, gridMeters, 0.0, {}, true, stop);
}

bool writeChartedWaterRaster(const std::filesystem::path& path, double gridMetres,
    std::span<const std::uint8_t> coverage, std::span<const std::uint8_t> land,
    std::span<const std::uint8_t> unsurveyed, std::span<const ChartedWaterArea> areas,
    std::span<const ChartedWaterSample> observations, std::stop_token stop) {
    if (coverage.empty() || areas.empty()) return false;
    chart::registerGdalDrivers();
    const auto decode = [](std::span<const std::uint8_t> wkb) {
        OGRGeometry* geometry{};
        if (OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &geometry, wkb.size(), wkbVariantIso) != OGRERR_NONE) {
            throw std::runtime_error("Cannot read normalized charted-water geometry");
        }
        return Geometry(geometry);
    };
    Bathymetry bathymetry;
    bathymetry.coverage.push_back(decode(coverage));
    if (!land.empty()) bathymetry.land.push_back(decode(land));
    if (!unsurveyed.empty()) bathymetry.exclusions.push_back(decode(unsurveyed));
    OGREnvelope footprint;
    for (const auto& area : areas) {
        checkStop(stop);
        auto shape = decode(area.geometry);
        if (!isPolygonal(*shape)) throw std::runtime_error("Charted-water raster requires polygonal depth areas");
        OGREnvelope extent;
        shape->getEnvelope(&extent);
        footprint.Merge(extent);
        bathymetry.depthAreas.push_back({std::move(shape), {area.shallow, area.deep},
            (extent.MaxX - extent.MinX) * (extent.MaxY - extent.MinY), area.dredged});
    }
    if (!footprint.IsInit()) return false;
    std::stable_sort(bathymetry.depthAreas.begin(), bathymetry.depthAreas.end(),
        [](const DepthArea& a, const DepthArea& b) { return a.dredged == b.dredged ? a.area > b.area : !a.dredged; });

    // Align the lattice to a global origin. The same partition at the same
    // resolution should not move its raster sample positions when bounds change.
    constexpr int maxSide = 256;
    const auto span = std::max(footprint.MaxX - footprint.MinX, footprint.MaxY - footprint.MinY);
    const auto step = std::max(gridMetres, std::exp2(std::ceil(std::log2(span / (maxSide - 3)))));
    if (!std::isfinite(step) || step < minGridMeters || step > maxGridMeters) return false;
    const auto x0 = std::floor(footprint.MinX / step) * step;
    const auto y0 = std::ceil(footprint.MaxY / step) * step;
    const Grid grid{x0, -y0, step, static_cast<int>(std::ceil((footprint.MaxX - x0) / step)) + 1,
                    static_cast<int>(std::ceil((y0 - footprint.MinY) / step)) + 1};
    if (grid.width < 2 || grid.height < 2 || grid.width > maxSide || grid.height > maxSide) return false;
    const auto masks = rasterize(bathymetry, grid, stop);
    std::vector<Sample> points;
    points.reserve(observations.size());
    for (const auto& observation : observations) {
        appendSample(points, {observation.x, -observation.y, observation.depth, observation.sounding});
    }
    const SampleTree samples(std::move(points));
    constexpr float missing = -32768;
    bool found = false;
    std::vector<float> heights(grid.size(), missing);
    for (int y = 0; y < grid.height; ++y) {
        checkStop(stop);
        for (int x = 0; x < grid.width; ++x) {
            const auto i = grid.index(x, y);
            if (!masks.isWater(i)) continue;
            const auto& area = bathymetry.depthAreas[static_cast<std::size_t>(masks.water[i] - 1)];
            if (const auto depth = samples.depthAt(grid, masks, area, x, y)) {
                heights[i] = -static_cast<float>(*depth);
                found = true;
            }
        }
    }
    if (!found) return false;

    // A raster's pixel centers approximate the vector coverage. Keep
    // the exact support too, so a subsequent warp cannot be used outside
    // this datum's own depth-area geometry.
    OGRMultiPolygon depthBounds;
    const auto appendPolygon = [&](const OGRGeometry& shape) {
        if (depthBounds.addGeometry(&shape) != OGRERR_NONE) {
            throw std::runtime_error("Cannot retain exact charted-water raster coverage");
        }
    };
    for (const auto& area : bathymetry.depthAreas) {
        checkStop(stop);
        if (wkbFlatten(area.geometry->getGeometryType()) == wkbPolygon) appendPolygon(*area.geometry);
        else for (const auto* part : *area.geometry->toMultiPolygon()) appendPolygon(*part);
    }
    Geometry domain(depthBounds.UnionCascaded());
    if (domain) domain.reset(domain->Intersection(bathymetry.coverage.front().get()));
    for (const auto* exclusions : {&bathymetry.land, &bathymetry.exclusions}) {
        for (const auto& exclusion : *exclusions) {
            checkStop(stop);
            if (domain) domain.reset(domain->Difference(exclusion.get()));
        }
    }
    if (!domain) throw std::runtime_error("Cannot determine exact charted-water raster coverage");
    if (domain->IsEmpty() || domain->getDimension() != 2) return false;
    constexpr auto maxFootprintBytes = 8U << 20;
    if (domain->WkbSize() > maxFootprintBytes) {
        throw std::runtime_error("Charted-water raster coverage exceeds the partition limit");
    }
    std::vector<unsigned char> wkb(domain->WkbSize());
    if (domain->exportToWkb(wkbNDR, wkb.data(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot encode exact charted-water raster coverage");
    }

    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    if (!driver) throw std::runtime_error("GeoTIFF driver for ENC relief is unavailable");
    const char* options[]{"COMPRESS=DEFLATE", "PREDICTOR=3", nullptr};
    Dataset raster(driver->Create(path.c_str(), grid.width, grid.height, 1, GDT_Float32, options), &GDALClose);
    OGRSpatialReference reference;
    reference.importFromEPSG(3857);
    double transform[]{grid.x0 - step * 0.5, step, 0, -grid.z0 + step * 0.5, 0, -step};
    auto* band = raster ? raster->GetRasterBand(1) : nullptr;
    if (!band || raster->SetSpatialRef(&reference) != CE_None || raster->SetGeoTransform(transform) != CE_None ||
        band->SetUnitType("m") != CE_None || band->SetNoDataValue(missing) != CE_None ||
        band->RasterIO(GF_Write, 0, 0, grid.width, grid.height, heights.data(), grid.width, grid.height,
                       GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Cannot write normalized charted-water raster");
    }
    CPLErrorReset();
    raster.reset();
    if (CPLGetLastErrorType() >= CE_Failure) throw std::runtime_error("Cannot close normalized charted-water raster");
    std::ofstream support(chartedWaterFootprint(path), std::ios::binary);
    support.write(reinterpret_cast<const char*>(wkb.data()), static_cast<std::streamsize>(wkb.size()));
    support.close();
    if (!support) {
        throw std::runtime_error("Cannot save exact charted-water raster coverage");
    }
    return true;
}

} // namespace harbor
