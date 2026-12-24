/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/chart_surface.hpp"

#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "charts/spatial_metadata.hpp"
#include "core/coordinates.hpp"
#include "enc/chart_observations.hpp"
#include "relief/enc_relief_constraints.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain.hpp"
#include "terrain/terrain_trace.hpp"

#include <ogr_geometry.h>

#include <array>
#include <cmath>
#include <mutex>

namespace chart {

#ifdef BBN_HAS_FEATURE_DATABASE
namespace {

class ProjectWater final : public OGRDefaultGeometryVisitor {
public:
    explicit ProjectWater(double reference) : reference_(reference) {}
    using OGRDefaultGeometryVisitor::visit;
    void visit(OGRPoint* p) override {
        const auto xy = nearestWorldCopy(toProjected({p->getX(), p->getY()}), reference_);
        p->setX(xy.x);
        p->setY(xy.y);
    }
private:
    double reference_;
};

using Polygon = harbor::WaterPolygon;
using Observation = harbor::ChartedWaterSample;

// Kept by the active generation, never written to the worldwide or regional DEM cache.
struct Observations {
    ResourceReservation reservation;
    std::vector<Polygon> polygons;
    std::vector<Observation> points;
    std::size_t bytes{};

    void account(std::size_t extra) {
        constexpr std::size_t limit = 8U << 20;
        if (extra > limit - bytes) throw std::length_error("ENC relief cell exceeds the observation budget");
        bytes += extra;
        if (reservation.bytes() && bytes > reservation.bytes() &&
            !reservation.tryGrow(std::max<std::size_t>(16384, bytes - reservation.bytes()))) {
            throw ResourcePressure("No room for ENC relief observations");
        }
    }

    void add(const ChartFeature& feature, double reference, std::stop_token stop) {
        const auto& type = feature.sourceType;
        const auto number = [&](std::string_view name) { return chartNumber(chartAttribute(feature, {name})); };
        // Do not interpolate across a local change of sounding datum.
        if (type == "M_SDAT") {
            if (number("VERDAT") != 12) throw std::runtime_error("Mixed ENC sounding datums");
            return;
        }
        if (feature.geometry.empty()) return;
        OGRGeometry* raw{};
        if (OGRGeometryFactory::createFromWkb(feature.geometry.data(), nullptr, &raw, feature.geometry.size(),
                                              wkbVariantIso) != OGRERR_NONE) {
            throw std::runtime_error("Cannot read ENC relief geometry");
        }
        const std::unique_ptr<OGRGeometry> geometry(raw);
        const auto kind = wkbFlatten(geometry->getGeometryType());
        if (type == "SOUNDG") {
            const auto* quality = chartAttribute(feature, {"QUASOU"});
            if (encodedObservationCode(quality ? &quality->value() : nullptr,
                                       [](auto code) { return code == 2 || code == 5 || code == 7; })) return;
            const auto spot = [&](const OGRPoint& p) {
                if (p.IsEmpty() || !p.Is3D() || !std::isfinite(p.getZ()) || p.getZ() < 0 || p.getZ() > 12000) return;
                const auto xy = nearestWorldCopy(toProjected({p.getX(), p.getY()}), reference);
                if (!std::isfinite(xy.x) || !std::isfinite(xy.y)) return;
                account(2 * sizeof(Observation));
                points.push_back({xy.x, xy.y, p.getZ(), true});
            };
            if (kind == wkbPoint) spot(*geometry->toPoint());
            if (kind == wkbMultiPoint) for (auto p : *geometry->toMultiPoint()) spot(*p);
            return;
        }
        if (type == "DEPCNT") {
            const auto depth = number("VALDCO");
            if (!depth || !(*depth >= 0 && *depth <= 12000)) return;
            const auto contour = [&](const OGRGeometry& line) {
                visitSegmentedContour(line, reference * 360 / worldWidth, 20, 1'000'000, [&](Point p) {
                    account(2 * sizeof(Observation));
                    points.push_back({p.x, p.y, *depth, false});
                }, stop);
            };
            if (kind == wkbLineString) contour(*geometry);
            if (kind == wkbMultiLineString) for (auto line : *geometry->toMultiLineString()) contour(*line);
            return;
        }
        if (kind != wkbPolygon && kind != wkbMultiPolygon) return;
        Polygon polygon{};
        if (type == "M_COVR") {
            const auto category = number("CATCOV");
            if (category != 1 && category != 2) return;
            polygon.kind = category == 1 ? Polygon::Kind::coverage : Polygon::Kind::exclusion;
        } else if (type == "LNDARE" || type == "UNSARE") {
            polygon.kind = Polygon::Kind::barrier;
        } else {
            auto& area = polygon.area;
            polygon.kind = Polygon::Kind::depth;
            area.shallow = number("DRVAL1");
            area.deep = number("DRVAL2");
            area.dredged = type == "DRGARE";
            if (!area.shallow || *area.shallow < 0 || (area.deep && *area.deep < *area.shallow)) {
                polygon.kind = Polygon::Kind::barrier;
            }
        }
        account(2 * sizeof(Polygon) + geometry->WkbSize());
        ProjectWater projection(reference);
        geometry->accept(&projection);
        OGREnvelope extent;
        geometry->getEnvelope(&extent);
        polygon.bounds = {extent.MinX, extent.MinY, extent.MaxX, extent.MaxY};
        polygon.area.geometry.resize(geometry->WkbSize());
        if (geometry->exportToWkb(wkbNDR, polygon.area.geometry.data(), wkbVariantIso) != OGRERR_NONE) {
            throw std::runtime_error("Cannot project ENC relief geometry");
        }
        polygons.push_back(std::move(polygon));
    }
};

} // namespace
#endif

class ChartDepth {
public:
#ifdef BBN_HAS_FEATURE_DATABASE
    explicit ChartDepth(std::shared_ptr<ResourceManager> resources) : resources_(std::move(resources)) {}

    const Observations* read(const Chart& chart, std::stop_token stop) {
        // A cancelled or memory-limited first read must be repeated.
        // TerrainEngine retries it after foreground work releases memory.
        // ThreadSanitizer hangs if std::call_once is used again after an exception.
        const std::scoped_lock lock(mutex_);
        if (!finished_) {
            try {
                load(chart, stop);
            } catch (const ResourcePressure&) {
                throw;
            } catch (const std::exception&) {
                if (stop.stop_requested()) throw;
                terrain_trace::instant("enc_depth_unavailable");
            }
            finished_ = true;
        }
        return data_.get();
    }
private:
    void load(const Chart& chart, std::stop_token stop) {
        const auto& generation = *chart.generation;
        FeatureStore store(generation.featureDatabase(), FeatureStore::Mode::readOnly,
                           {.pageCacheKiB = 128, .resources = resources_});
        const auto records = store.records(generation.version(), stop, 128);
        if (!records) return;
        const auto& m = records->metadata;
        if (m.standard != EncStandard::s57 || m.producer != "550" || m.depthDatum != "12" ||
            m.horizontalCrs != "EPSG:4326" || m.depthUnits != "m" || m.usageBand < 4 || m.usageBand > 6) return;
        auto data = std::make_unique<Observations>();
        if (resources_) {
            auto budget = resources_->tryReserve(ResourceKind::relief, 16384);
            if (!budget) throw ResourcePressure("ENC terrain observations");
            data->reservation = std::move(*budget);
        }
        constexpr std::array<std::string_view, 8> types{
            "M_COVR", "M_SDAT", "LNDARE", "UNSARE", "DEPARE", "DRGARE", "DEPCNT", "SOUNDG"};
        records->replaySourceTypes(types, ChartRecordLinks::optional, [&](const ChartFeature& f, std::size_t) {
            data->add(f, chart.bounds.center().x, stop);
        }, stop);
        if (stop.stop_requested()) throw std::runtime_error("Cancelled ENC relief read");
        std::ranges::sort(data->points, {}, &Observation::x);
        terrain_trace::instant("enc_depth_observations", {}, data->points.size());
        data_ = std::move(data);
    }

    std::mutex mutex_;
    bool finished_{};
    std::shared_ptr<ResourceManager> resources_;
    std::unique_ptr<Observations> data_;
#endif
};

ChartSurface::ChartSurface(std::span<const Owner> charts, const std::shared_ptr<ResourceManager>& resources,
                           const ChartSurface* previous) {
    for (const auto& chart : charts) {
        if (!chart || !chart->atlas || chart->rasterPage) continue;
        const auto bounds = chart->meshPage ? chart->meshPage->region : chart->bounds;
        if (!bounds.valid()) continue;
        std::shared_ptr<ChartDepth> depth;
#ifdef BBN_HAS_FEATURE_DATABASE
        if (chart->generation && !chart->generation->featureDatabase().empty() &&
            (chart->name.starts_with("US4") || chart->name.starts_with("US5") || chart->name.starts_with("US6"))) {
            const auto reuse = [&](const auto& cells) {
                for (const auto& cell : cells) {
                    if (cell.depth && cell.owner->generation == chart->generation) return cell.depth;
                }
                return std::shared_ptr<ChartDepth>{};
            };
            if (previous) depth = reuse(previous->cells_);
            if (!depth) depth = reuse(cells_);
            if (!depth) depth = std::make_shared<ChartDepth>(resources);
        }
#else
        (void)resources;
        (void)previous;
#endif
        cells_.push_back({chart, bounds, std::move(depth)});
    }
}

void ChartSurface::applyDepths(const HeightTile& tile, Bounds area, const Mask& mask,
                               std::shared_ptr<HeightTile>& result, std::stop_token stop) const {
#ifdef BBN_HAS_FEATURE_DATABASE
    const auto coarse = [&](std::size_t i) {
        const auto index = tile.sampleSource(i);
        const auto& name = index < tile.contributions.size() ? tile.contributions[index].source : tile.provenance.source;
        return name.starts_with("GEBCO") || name.starts_with("ETOPO");
    };
    if (!tile.contributions.empty() && std::ranges::none_of(tile.contributions, [](const auto& entry) {
        return entry.source.starts_with("GEBCO") || entry.source.starts_with("ETOPO");
    })) return;
    const double step = std::ldexp(worldWidth / HeightTile::intervals, -tile.id.zoom);
    struct Estimate { const Chart* source{}; std::int16_t z{}; TerrainSurface surface{TerrainSurface::water}; };
    std::array<Estimate, HeightTile::side * HeightTile::side> estimates{};
    for (const auto& cell : cells_) {
        if (!cell.depth) continue;
        const auto local = localArea(area, cell.bounds);
        if (!cell.bounds.intersects(local)) continue;
        if (stop.stop_requested()) return;
        try {
            const auto* data = cell.depth->read(*cell.owner, stop);
            if (!data) continue;
            harbor::sampleChartedWater(local, step, data->polygons, data->points,
                [&](std::size_t i, std::optional<double> depth) {
                    const Point point{local.west + i % HeightTile::side * step, local.north - i / HeightTile::side * step};
                    if (!cell.bounds.intersects({point.x, point.y, point.x, point.y})) return;
                    // The last covering cell owns this knot, including unsurveyed gaps.
                    estimates[i] = {};
                    if (mask[i] == Surface::land || mask[i] == Surface::drying) {
                        // An ocean pixel in a coarse grid may continue well
                        // underneath a charted island. Close the visual shore
                        // at sea level instead of dropping back to the seabed.
                        if (tile.elevations[i] < 0) {
                            const auto material = mask[i] == Surface::land ? TerrainSurface::land : TerrainSurface::drying;
                            estimates[i] = {cell.owner.get(), 0, material};
                        }
                    } else if (depth) {
                        estimates[i] = {cell.owner.get(), static_cast<std::int16_t>(-std::lround(*depth))};
                    }
                }, stop);
        } catch (const ResourcePressure&) {
            throw;
        } catch (const std::exception&) {
            // Keep the original elevation grid if a mask is unavailable.
            if (!stop.stop_requested()) terrain_trace::instant("enc_depth_unavailable", tile.id);
            return;
        }
    }
    std::size_t changed{}, water{};
    for (std::size_t i = 0; i < estimates.size(); ++i) {
        const auto [source, z, surface] = estimates[i];
        if (!source || !coarse(i) ||
            tile.elevations[i] == HeightTile::noData || tile.classification[i] == TerrainSurface::drying) continue;
        if (!result) result = std::make_shared<HeightTile>(tile);
        if (result->sampleSources.empty()) {
            for (std::size_t j = 0; j < estimates.size(); ++j) result->sampleSources.push_back(tile.sampleSource(j));
        }
        auto& entries = result->contributions;
        const auto& version = source->generation->version().fingerprint;
        auto entry = std::ranges::find_if(entries, [&](const auto& c) { return c.generation == version; });
        if (entry == entries.end()) {
            if (entries.size() == HeightTile::maximumContributors) continue;
            entries.push_back({.source = "NOAA ENC " + source->name, .generation = version, .datum = "S57:12"});
            entry = std::prev(entries.end());
        }
        auto& index = result->sampleSources[i];
        if (index < entries.size() && entries[index].sampleCount) --entries[index].sampleCount;
        index = static_cast<std::uint8_t>(entry - entries.begin());
        ++entry->sampleCount;
        result->elevations[i] = z;
        result->classification[i] = surface;
        ++changed;
        water += surface == TerrainSurface::water;
    }
    if (changed) {
        result->provenance.source = tile.provenance.source.text() + " / NOAA ENC";
        result->provenance.datumStatus = TerrainDatumStatus::approximate;
        result->provenance.uncertaintyMetres = -1;
        result->maximumError = std::max(tile.maximumError, terrainGeometricError(*result));
        terrain_trace::instant("enc_depth_samples", tile.id, water);
        terrain_trace::instant("enc_shore_samples", tile.id, changed - water);
    }
#else
    (void)tile; (void)area; (void)mask; (void)result; (void)stop;
#endif
}

} // namespace chart
