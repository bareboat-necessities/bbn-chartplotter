/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "terrain/terrain.hpp"
#include "util/gdal_registration.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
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
#include <tuple>
#include <utility>
#include <vector>

#include <cpl_error.h>
#include <gdal_alg.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>

namespace harbor {
namespace {

constexpr std::size_t maxSamples = 1'000'000;

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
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
    std::vector<Geometry> barriers;
    std::vector<Geometry> unsurveyed;
    std::vector<Geometry> inland;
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
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("Terrain preparation stopped");
    }
}

bool isPolygonal(const OGRGeometry& geometry) {
    const auto type = wkbFlatten(geometry.getGeometryType());
    return type == wkbPolygon || type == wkbMultiPolygon;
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
    static constexpr int land = 2, barrier = 3, unsurveyed = 4, inland = 5;
    std::vector<std::int32_t> cover;
    std::vector<std::int32_t> water;
    std::span<const DepthArea> areas;

    // Chebyshev distance to a different depth area, land or the grid exterior.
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
                        const auto same = [&](std::size_t other) {
                            return water[index] == water[other] ? int(waterClearance[other]) : 0;
                        };
                        const int nearest = std::min({same(previous - 1), same(previous),
                            same(previous + 1), same(grid.index(x - direction, row))});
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

    const DepthArea& area(std::size_t index) const {
        return areas[static_cast<std::size_t>(water[index] - 1)];
    }
};

Masks rasterize(const Bathymetry& data, const Grid& grid, std::stop_token stop) {
    Rasterizer rasterizer(grid, stop);
    rasterizer.clear(data.coverage.empty() ? 1.0 : 0.0);
    rasterizer.burn(data.coverage, 1.0);
    rasterizer.burn(data.exclusions, 0.0);

    auto cover = rasterizer.read();
    if (!data.land.empty() || !data.barriers.empty() || !data.unsurveyed.empty()) {
        rasterizer.clear(0.0);
        rasterizer.burn(data.unsurveyed, Masks::unsurveyed);
        rasterizer.burn(data.land, Masks::land);
        rasterizer.burn(data.barriers, Masks::barrier);
        const auto mask = rasterizer.read();
        for (std::size_t i = 0; i < cover.size(); ++i) {
            if (cover[i] == 1 && mask[i]) cover[i] = mask[i];
        }
    }

    // NOAA draws inland water polygons over the enclosing land area.
    // Only cut this cell's land. Keep exclusions, drying areas and the
    // original depth mask, including holes in the inland polygons.
    if (!data.inland.empty()) {
        rasterizer.clear(0.0);
        rasterizer.burn(data.inland, 1.0);
        const auto wet = rasterizer.read();
        for (std::size_t i = 0; i < cover.size(); ++i)
            if (cover[i] == Masks::land && wet[i]) cover[i] = Masks::inland;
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
    Masks masks{std::move(cover), rasterizer.read(), data.depthAreas, {}};
    masks.indexWater(grid, stop);
    return masks;
}

void appendSample(std::vector<Sample>& samples, Sample sample) {
    if (!std::isfinite(sample.x) || !std::isfinite(sample.z) ||
        !std::isfinite(sample.value) || std::abs(sample.value) > 12'000.0) {
        return;
    }
    if (samples.size() == maxSamples) {
        throw std::runtime_error("Normalized charted-water partition exceeds the observation limit");
    }
    samples.push_back(sample);
}

class SampleTree {
public:
    explicit SampleTree(std::vector<Sample> samples) : points_(std::move(samples)) {
        partition(points_.begin(), points_.end(), 0);
    }

    std::optional<double> depthAt(const Grid& grid, const Masks& masks, const DepthArea& area,
                                  int column, int row, double searchRadius = 0) const {
        const double radius = searchRadius ? searchRadius : std::clamp(22.0 * grid.step, 200.0, 600.0);
        // The shortcut is valid only within a continuous depth area.
        const double clearance = (masks.waterClearance[grid.index(column, row)] - 1) * grid.step;
        if (const auto estimate = interpolate(grid, masks, area.depth, grid.x(column), grid.z(row),
                                              radius, clearance * clearance)) {
            return area.depth.clamp(*estimate);
        }
        if (searchRadius) return std::nullopt;
        if (area.depth.shallow && area.depth.deep) {
            return (*area.depth.shallow + *area.depth.deep) * 0.5;
        }
        if (area.dredged) {
            return area.depth.shallow;
        }
        return std::nullopt;
    }

private:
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
        explicit Candidates(double radius) : radiusSquared(radius) {}

        static constexpr std::size_t capacity = 16;
        std::array<Candidate, capacity> values;
        std::size_t count = 0;
        double radiusSquared;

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

    // Fit a plane in coordinates relative to the query knot. Accumulate
    // the weighted moments in one pass over the visible observations.
    struct LocalPlane {
        double weight{}, depth{}, dx{}, dz{};
        double xx{}, xz{}, zz{}, xDepth{}, zDepth{};
        double shallow{std::numeric_limits<double>::max()};
        double deep{std::numeric_limits<double>::lowest()};
        int count{};

        void add(double x, double z, double value, double w) {
            ++count;
            weight += w;
            depth += w * value;
            dx += w * x;
            dz += w * z;
            xx += w * x * x;
            xz += w * x * z;
            zz += w * z * z;
            xDepth += w * x * value;
            zDepth += w * z * value;
            shallow = std::min(shallow, value);
            deep = std::max(deep, value);
        }

        std::optional<double> estimate() const {
            if (!count) return std::nullopt;
            const double mean = depth / weight;
            if (count < 3 || shallow == deep) return mean;

            // Center the normal equations at the weighted centroid. A small
            // trace-relative penalty damps slopes across nearly collinear
            // contours without depending on grid resolution.
            const double a = xx - dx * dx / weight;
            const double b = xz - dx * dz / weight;
            const double c = zz - dz * dz / weight;
            const double ridge = 0.01 * (a + c);
            const double det = (a + ridge) * (c + ridge) - b * b;
            if (det <= 1e-10) return mean;
            const double u = xDepth - dx * mean;
            const double v = zDepth - dz * mean;
            const double gx = ((c + ridge) * u - b * v) / det;
            const double gz = ((a + ridge) * v - b * u) / det;
            // Outside the sampled patch never invent a deeper channel or
            // a shallower obstruction than the contributing observations.
            return std::clamp(mean - (gx * dx + gz * dz) / weight, shallow, deep);
        }
    };

    std::optional<double> interpolate(const Grid& grid, const Masks& masks, const DepthRange& range,
                                      double x, double z, double radius, double clearSquared) const {
        Candidates nearest(radius * radius);
        if (range.shallow || range.deep) {
            const auto& accepted = acceptedBy(range);
            search(accepted.begin(), accepted.end(), 0, x, z, nearest);
        } else {
            search(points_.begin(), points_.end(), 0, x, z, nearest);
        }
        LocalPlane plane;
        const double smoothing = 0.25 * grid.step;
        for (auto candidate = nearest.values.begin(); candidate != nearest.end(); ++candidate) {
            if (candidate->distanceSquared < 1.0e-6) {
                return candidate->sample->value;
            }
            if (candidate->distanceSquared > clearSquared && !visible(grid, masks, x, z, *candidate)) {
                continue;
            }
            const double importance = candidate->sample->spot ? 2.0 : 1.0;
            const double weight = importance / (candidate->distanceSquared + smoothing * smoothing);
            const auto& sample = *candidate->sample;
            plane.add(sample.x - x, sample.z - z, sample.value, weight);
        }
        return plane.estimate();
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

    static bool visible(const Grid& grid, const Masks& masks, double x, double z, const Candidate& candidate) {
        const int steps = static_cast<int>(std::ceil(2.0 * std::sqrt(candidate.distanceSquared) / grid.step));
        if (steps <= 1) {
            return true;
        }
        const auto& sample = *candidate.sample;
        const double startColumn = (x - grid.x0) / grid.step;
        const double startRow = (z - grid.z0) / grid.step;
        const double columnStep = (sample.x - x) / (grid.step * steps);
        const double rowStep = (sample.z - z) / (grid.step * steps);
        for (int step = 1; step < steps; ++step) {
            const int column = static_cast<int>(std::floor(startColumn + columnStep * step + 0.5));
            const int row = static_cast<int>(std::floor(startRow + rowStep * step + 0.5));
            if (column < 0 || row < 0 || column >= grid.width || row >= grid.height) {
                return false;
            }
            const auto i = grid.index(column, row);
            // Do not blend across a shoal or channel into another patch
            // of the original depth band on its far side.
            if (!masks.isWater(i) || !masks.area(i).depth.accepts(sample.value)) return false;
        }
        return true;
    }

    std::vector<Sample> points_;
    mutable std::map<std::pair<std::optional<double>, std::optional<double>>, std::vector<const Sample*>> accepted_;
};

Geometry decode(std::span<const std::uint8_t> wkb) {
    OGRGeometry* geometry{};
    if (OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &geometry, wkb.size(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot read normalized charted-water geometry");
    }
    return Geometry(geometry);
}

// Interpolate the land mask using distance to its original edges. A knot
// can share a triangle with a different material at most sqrt(2) steps away.
// Work in tile-local grid units and only visit knots in that narrow strip.
class ShoreDistances final : public OGRDefaultGeometryVisitor {
    static constexpr int side = chart::HeightTile::side;
    static constexpr double reach = 1.5;
    chart::Bounds knots_;
    double step_;
    std::array<std::uint8_t, side * side> distances_{};

public:
    ShoreDistances(chart::Bounds knots, double step) : knots_(knots), step_(step) {}

    std::uint8_t operator[](std::size_t i) const { return distances_[i]; }

    void visit(OGRLinearRing* ring) override {
        const auto point = [&](int i) {
            return chart::Point{(ring->getX(i) - knots_.west) / step_, (knots_.north - ring->getY(i)) / step_};
        };
        for (int i = 1; i < ring->getNumPoints(); ++i) {
            const auto a = point(i - 1), b = point(i);
            const auto left = std::max(0., std::ceil(std::min(a.x, b.x) - reach));
            const auto top = std::max(0., std::ceil(std::min(a.y, b.y) - reach));
            const auto right = std::min(side - 1., std::max(a.x, b.x) + reach);
            const auto bottom = std::min(side - 1., std::max(a.y, b.y) + reach);
            if (left > right || top > bottom) continue;
            const double dx = b.x - a.x, dy = b.y - a.y;
            const double length2 = dx * dx + dy * dy;
            if (!std::isfinite(length2) || length2 == 0) continue;
            for (int y = static_cast<int>(top); y <= bottom; ++y) {
                for (int x = static_cast<int>(left); x <= right; ++x) {
                    const double t = std::clamp(((x - a.x) * dx + (y - a.y) * dy) / length2, 0., 1.);
                    const double u = x - a.x - t * dx, v = y - a.y - t * dy;
                    const double d2 = u * u + v * v;
                    if (d2 > reach * reach) continue;
                    // Reserve zero for the DEM fallback. Keep the rasterizer's
                    // land/water decision even on an exact polygon vertex.
                    const auto d = std::max(1L, std::lround(40 * std::sqrt(d2)));
                    auto& nearest = distances_[y * side + x];
                    if (!nearest || d < nearest) nearest = static_cast<std::uint8_t>(d);
                }
            }
        }
    }
};

void orderAreas(Bathymetry& bathymetry) {
    std::stable_sort(bathymetry.depthAreas.begin(), bathymetry.depthAreas.end(),
        [](const DepthArea& a, const DepthArea& b) { return a.dredged == b.dredged ? a.area > b.area : !a.dredged; });
}

} // namespace

double chartedWaterRadius(double step, bool inland) {
    // Inland soundings can be hundreds of metres apart. Keep the same
    // physical search through successive zooms, with bounded mask memory.
    if (inland) return std::min(1000., 210 * step);
    // The finest level halves the grid interval. Keep the same physical
    // support as level 17 so zooming in does not discard nearby evidence.
    constexpr auto level17Step = chart::worldWidth / (chart::HeightTile::intervals * (1 << 17));
    return std::min({600.0, 44 * step, 22 * std::max(step, level17Step)});
}

void sampleChartedWater(chart::Bounds knots, double step, std::span<const WaterPolygon> polygons,
    std::span<const ChartedWaterSample> observations,
    const std::function<void(std::size_t, ChartedWaterDepth)>& visit, std::stop_token stop, WaterSearch search) {
    // Include the entire observation search and visibility path on both
    // sides of an edge, even when a neighbour is not resident.
    constexpr int side = chart::HeightTile::side;
    const auto wide = [](const auto& range) {
        return range.shallow && range.deep && *range.deep - *range.shallow > 10;
    };
    const bool extended = search == WaterSearch::local || (search == WaterSearch::lake &&
        std::ranges::any_of(polygons, [&](const WaterPolygon& p) {
            return p.kind == WaterPolygon::Kind::depth && p.bounds.intersects(knots) && wide(p.area);
        }));
    const double radius = chartedWaterRadius(step, extended);
    const double normalRadius = chartedWaterRadius(step);
    const int pad = 1 + static_cast<int>(std::ceil(radius / step));
    const auto margin = pad * step;
    const chart::Bounds window{knots.west - margin, knots.south - margin, knots.east + margin, knots.north + margin};
    const Grid grid{window.west, -window.north, step, side + 2 * pad, side + 2 * pad};
    Bathymetry data;
    for (const auto& polygon : polygons) {
        if (!window.intersects(polygon.bounds)) continue;
        checkStop(stop);
        const auto& area = polygon.area;
        auto shape = decode(area.geometry);
        const auto& b = polygon.bounds;
        switch (polygon.kind) {
        case WaterPolygon::Kind::coverage: data.coverage.push_back(std::move(shape)); break;
        case WaterPolygon::Kind::exclusion: data.exclusions.push_back(std::move(shape)); break;
        case WaterPolygon::Kind::land: data.land.push_back(std::move(shape)); break;
        case WaterPolygon::Kind::unsurveyed: data.unsurveyed.push_back(std::move(shape)); break;
        case WaterPolygon::Kind::inland: data.inland.push_back(std::move(shape)); break;
        case WaterPolygon::Kind::barrier:
            // An inland lock wall can be encoded as a depth area ending
            // at zero with no lower bound. Use its boundary where the
            // land DEM is already dry. Never interpolate into the area.
            if (search != WaterSearch::coastal && !area.dredged && !area.shallow && area.deep == 0) {
                data.land.push_back(std::move(shape));
            } else {
                data.barriers.push_back(std::move(shape));
            }
            break;
        case WaterPolygon::Kind::depth:
            data.depthAreas.push_back({std::move(shape), {area.shallow, area.deep},
                (b.east - b.west) * (b.north - b.south), area.dredged});
            break;
        }
    }
    if (data.coverage.empty()) return;
    chart::registerGdalDrivers();
    orderAreas(data);
    const auto masks = rasterize(data, grid, stop);
    ShoreDistances shore(knots, step);
    for (const auto& polygon : data.land) {
        checkStop(stop);
        polygon->accept(&shore);
    }
    std::vector<Sample> points;
    std::array<std::optional<double>, side * side> soundings{};
    const auto first = std::ranges::lower_bound(observations, window.west, {}, &ChartedWaterSample::x);
    for (auto it = first; it != observations.end() && it->x <= window.east; ++it) {
        if (it->y >= window.south && it->y <= window.north) {
            appendSample(points, {it->x, -it->y, it->depth, it->sounding});
            // Preserve the least charted depth at its nearest display knot.
            // Otherwise several deeper neighbours can erase a narrow peak
            // whenever its sounding falls between grid positions.
            if (!it->sounding) continue;
            const int x = static_cast<int>(std::floor((it->x - knots.west) / step + .5));
            const int y = static_cast<int>(std::floor((knots.north - it->y) / step + .5));
            if (x < 0 || x >= side || y < 0 || y >= side) continue;
            const auto i = grid.index(x + pad, y + pad);
            if (!masks.isWater(i) || !masks.area(i).depth.accepts(it->depth)) continue;
            auto& depth = soundings[y * side + x];
            if (!depth || it->depth < *depth) depth = masks.area(i).depth.clamp(it->depth);
        }
    }
    const SampleTree samples(std::move(points));
    for (int y = 0; y < side; ++y) {
        checkStop(stop);
        for (int x = 0; x < side; ++x) {
            const auto i = grid.index(x + pad, y + pad);
            if (!masks.cover[i]) continue;
            ChartedWaterDepth depth;
            depth.land = masks.cover[i] == Masks::land;
            depth.unsurveyed = masks.cover[i] == Masks::unsurveyed;
            depth.inland = masks.cover[i] == Masks::inland;
            depth.barrier = masks.cover[i] == Masks::barrier;
            if (depth.land || masks.cover[i] == 1) depth.shoreDistance = shore[y * side + x];
            if (masks.isWater(i)) {
                const auto& area = masks.area(i);
                depth.observation = soundings[y * side + x];
                if (!depth.observation) {
                    // A wide band on only one side of a tile boundary may
                    // change the padding, never the support of a narrow band.
                    const auto support = search == WaterSearch::lake && !wide(area.depth) ? normalRadius : radius;
                    depth.observation = samples.depthAt(grid, masks, area, x + pad, y + pad, support);
                }
                depth.shallow = area.depth.shallow;
                depth.deep = area.depth.deep;
            }
            visit(y * side + x, depth);
        }
    }
}

bool writeChartedWaterRaster(const std::filesystem::path& path, double gridMetres,
    std::span<const std::uint8_t> coverage, std::span<const std::uint8_t> land,
    std::span<const std::uint8_t> unsurveyed, std::span<const ChartedWaterArea> areas,
    std::span<const ChartedWaterSample> observations, std::stop_token stop) {
    if (coverage.empty() || areas.empty()) return false;
    chart::registerGdalDrivers();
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
    orderAreas(bathymetry);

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
            const auto& area = masks.area(i);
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
    Dataset raster(driver->Create(chart::platform::narrow(path).c_str(), grid.width, grid.height, 1, GDT_Float32, options), &GDALClose);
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
