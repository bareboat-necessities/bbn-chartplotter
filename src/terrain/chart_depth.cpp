/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/chart_surface.hpp"
#include "terrain/packed_depth.hpp"
#include "terrain/terrain_store.hpp"
#include "charts/pack_roots.hpp"

#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "charts/spatial_metadata.hpp"
#include "core/coordinates.hpp"
#include "enc/chart_observations.hpp"
#include "relief/enc_relief_constraints.hpp"
#include "relief/relief_providers.hpp"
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

// A land DEM can contain the surface of a channel or lake. Like a global
// grid, it can be refined using either observations or bounded depth areas.
bool landModel(const SharedName& name) {
    return std::ranges::any_of(reliefProviders(), [&](const auto& provider) {
        return provider.landOnly && name == provider.name;
    });
}

bool coarseSource(const SharedName& name) {
    return name.starts_with("GEBCO") || name.starts_with("ETOPO") || landModel(name);
}

// Subdivision preserves attribution but cannot recover details between
// the parent knots. Only observations may displace those regional samples.
// Keep directly sampled bathymetry and chart overlays already on this grid.
bool acceptsChartDepth(const HeightTile& tile, std::size_t source, bool observed) {
    if (observed && source < tile.interpolatedSources) return true;
    return coarseSource(source < tile.contributions.size() ? tile.contributions[source].source : tile.provenance.source);
}

// Keep land-edge geometry independent of depth availability. Only apply it
// where the final material agrees with this chart, including the water knots
// just outside an island for which no sounding was available.
struct ChartShore {
    std::array<std::int8_t, HeightTile::side * HeightTile::side> distances{};
    std::array<float, HeightTile::side * HeightTile::side> planes{};
    std::array<bool, HeightTile::side * HeightTile::side> unsurveyed{};
    std::array<bool, HeightTile::side * HeightTile::side> retainedWater{};

    void record(std::size_t i, const harbor::ChartedWaterDepth& water, double plane = 0, bool relative = false) {
        retainedWater[i] = false;
        unsurveyed[i] = relative && water.unsurveyed;
        planes[i] = static_cast<float>(plane);
        distances[i] = static_cast<std::int8_t>(water.land ? water.shoreDistance : -water.shoreDistance);
    }

    void apply(const HeightTile& tile, std::shared_ptr<HeightTile>& result) const {
        for (std::size_t i = 0; i < distances.size(); ++i) {
            // A land DEM also covers lake surfaces. Keep its elevation and
            // provenance across survey gaps, without drawing a false island.
            if (unsurveyed[i] && tile.classification[i] == TerrainSurface::land) {
                if (!result) result = std::make_shared<HeightTile>(tile);
                result->classification[i] = TerrainSurface::water;
                if (planes[i] && result->shorePlanes.empty()) result->shorePlanes.resize(planes.size());
                if (!result->shorePlanes.empty()) result->shorePlanes[i] = planes[i];
                continue;
            }
            const int d = distances[i];
            if ((!d && !retainedWater[i]) || !acceptsChartDepth(tile, tile.sampleSource(i), true)) continue;
            const auto& current = result ? *result : tile;
            if (current.classification[i] != (d > 0 ? TerrainSurface::land : TerrainSurface::water) ||
                ((!d || current.shoreDistance(i) == std::abs(d)) && current.shorePlane(i) == planes[i])) continue;
            if (!result) result = std::make_shared<HeightTile>(tile);
            if (d) {
                if (result->shoreDistances.empty()) result->shoreDistances.resize(distances.size());
                result->shoreDistances[i] = static_cast<std::uint8_t>(std::abs(d));
            }
            if (planes[i] && result->shorePlanes.empty()) result->shorePlanes.resize(planes.size());
            if (!result->shorePlanes.empty()) result->shorePlanes[i] = planes[i];
        }
    }
};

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

    void add(const ChartFeature& feature, double reference, std::stop_token stop,
             const Bounds* window = nullptr) {
        const auto outside = [&](Point p) {
            return window && (p.x < window->west || p.x > window->east ||
                              p.y < window->south || p.y > window->north);
        };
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
                if (!std::isfinite(xy.x) || !std::isfinite(xy.y) || outside(xy)) return;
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
                    if (outside(p)) return;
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
        } else if (type == "LNDARE") {
            polygon.kind = Polygon::Kind::land;
        } else if (type == "UNSARE") {
            polygon.kind = Polygon::Kind::unsurveyed;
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
    if (!tile.interpolatedSources && !tile.contributions.empty() &&
        std::ranges::none_of(tile.contributions, coarseSource, &TerrainSourceContribution::source)) return;
    const double step = std::ldexp(worldWidth / HeightTile::intervals, -tile.id.zoom);
    struct Estimate { const Chart* source{}; double z{}; TerrainSurface surface{TerrainSurface::water}; };
    std::array<Estimate, HeightTile::side * HeightTile::side> estimates{};
    ChartShore shore;
    for (const auto& cell : cells_) {
        if (!cell.depth) continue;
        const auto local = localArea(area, cell.bounds);
        if (!cell.bounds.intersects(local)) continue;
        if (stop.stop_requested()) return;
        try {
            const auto* data = cell.depth->read(*cell.owner, stop);
            if (!data) continue;
            harbor::sampleChartedWater(local, step, data->polygons, data->points,
                [&](std::size_t i, harbor::ChartedWaterDepth water) {
                    const auto depth = water.observation;
                    const Point point{local.west + i % HeightTile::side * step, local.north - i / HeightTile::side * step};
                    if (!cell.bounds.intersects({point.x, point.y, point.x, point.y})) return;
                    shore.record(i, water);
                    // The last covering cell owns this knot, including unsurveyed gaps.
                    estimates[i] = {};
                    const bool land = mask[i] == Surface::land || (mask[i] == Surface::unknown &&
                        water.land && tile.sampleSource(i) < tile.interpolatedSources);
                    if (land || mask[i] == Surface::drying) {
                        // An ocean pixel in a coarse grid may continue well
                        // underneath a charted island. Close the visual shore
                        // at sea level instead of dropping back to the seabed.
                        if (tile.displayElevation(i) < 0 || (land && tile.sampleSource(i) < tile.interpolatedSources &&
                                                              tile.classification[i] != TerrainSurface::land)) {
                            const auto material = land ? TerrainSurface::land : TerrainSurface::drying;
                            estimates[i] = {cell.owner.get(), std::max(0.0, tile.displayElevation(i)), material};
                        }
                    } else if (depth) {
                        estimates[i] = {cell.owner.get(), -*depth};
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
        if (!source || !acceptsChartDepth(tile, tile.sampleSource(i), true) ||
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
        result->setDisplayElevation(i, z);
        result->classification[i] = surface;
        ++changed;
        water += surface == TerrainSurface::water;
    }
    shore.apply(tile, result);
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

#ifdef BBN_HAS_FEATURE_DATABASE
namespace {
struct PackedEstimate {
    std::string name, fingerprint, datum;
    double plane{};
    double height{};
    enum class Evidence { range, observation, land } evidence{};
};

// Cross-check the IGLD85 note against the NOAA lake and station table
// https://tidesandcurrents.noaa.gov/gldatums.html. The December 2026
// Oswego and Duluth exchange sets repeat Lake Michigan's 176 m value.
// Limit corrections to reviewed cells and to the suspect or missing value.
// Nearby river, lock and multi-lake cells do not have a single plane.
std::optional<double> lakeReference(std::string_view name, std::optional<double> note) {
    constexpr std::string_view ontario[] = {
        "US4NY1JH","US4NY1JI","US4NY1KH","US4NY1KI","US4NY1KJ","US4NY1LI","US4NY1LJ",
        "US5NY4LG","US5NY4LH","US5NY4MG","US5NY4MH","US5NY4MI","US5NY4NG","US5NY4NH",
        "US5NY4NI","US5NY4OG","US5NY4OH","US5NY4OI"};
    constexpr std::string_view superior[] = {
        "US4MI2PK","US4MN1DF","US4MN1DG","US4MN1DH","US4MN1DI","US4MN1DJ","US4MN1EF",
        "US4MN1EG","US4MN1EH","US4MN1FJ","US4MN1FK","US4MN1GK"};
    if (note == 176) {
        if (std::ranges::find(ontario,name) != std::end(ontario)) return 74.2;
        if (name == "US2GRLBA") return 183.2;
    } else if (!note) {
        if (std::ranges::find(superior,name) != std::end(superior)) return 183.2;
        if (name == "US5MI87M" || name == "US5MI88M") return 176;
    }
    return note;
}

// Replay only records intersecting this tile and its interpolation margin.
// The query sorts integer keys, leaving large WKB blobs out of the sorter.
void readDepthWindow(sqlite3* db, const HeightTile& tile, std::span<PackedEstimate> estimates,
                     ChartShore& shore, std::stop_token stop) {
    const auto nw = terrainTileSample(tile.id,-1,-1);
    const auto se = terrainTileSample(tile.id,HeightTile::intervals+1,HeightTile::intervals+1);
    const Bounds knots{nw.x,se.y,se.x,nw.y};
    const auto step = std::ldexp(worldWidth / HeightTile::intervals,-tile.id.zoom);
    const auto hasLandModel = std::ranges::any_of(tile.contributions, landModel, &TerrainSourceContribution::source);
    const auto margin = harbor::chartedWaterRadius(step, hasLandModel) + 2 * step;
    const Bounds window{knots.west-margin,knots.south-margin,knots.east+margin,knots.north+margin};
    const auto lo = toGeographic({window.west,window.south});
    const auto hi = toGeographic({window.east,window.north});
    // Keep both scans indexable when the halo wraps around the date line.
    // UNION also handles geometries whose envelope spans both halves.
    const bool wrap = lo.longitude > hi.longitude;
    const std::string scan = R"(
        SELECT s.cell,s.datum,s.id FROM bounds b CROSS JOIN shapes s ON s.id=b.id
        WHERE b.w<=? AND b.e>=? AND b.s<=? AND b.n>=? )";
    sqlite::Statement keys(db,scan + (wrap ? "UNION " + scan : "") + "ORDER BY 1,2,3");
    keys.bind(1,wrap ? 180.0 : hi.longitude); keys.bind(2,lo.longitude);
    keys.bind(3,hi.latitude); keys.bind(4,lo.latitude);
    if (wrap) {
        keys.bind(5,hi.longitude); keys.bind(6,-180.0);
        keys.bind(7,hi.latitude); keys.bind(8,lo.latitude);
    }
    sqlite::Statement record(db,"SELECT kind,a,b,wkb FROM shapes WHERE id=?");
    sqlite::Statement cell(db,"SELECT name,fingerprint,plane,datum FROM cells WHERE id=?");
    bool more = keys.row();
    while (more && !stop.stop_requested()) {
        const auto id = keys.integer(0);
        cell.bind(1,id);
        if (!cell.row()) throw std::runtime_error("Missing depth cell");
        std::optional<double> plane;
        if (!cell.null(2)) plane = cell.real(2);
        if (cell.textView(3)=="S57:25") plane = lakeReference(cell.textView(0),plane);
        // A local sounding reference does not identify an absolute plane.
        // Use relative relief only on a land DEM, which represents the
        // surface of inland water. Never subtract it from bathymetry.
        const bool relative = !plane && cell.textView(3) == "S57:24";
        if (relative ? !hasLandModel : (!plane || tile.id.zoom < 12)) {
            cell.reset();
            do { more = keys.row(); } while (more && keys.integer(0)==id && !stop.stop_requested());
            continue;
        }
        PackedEstimate source{cell.text(0),cell.text(1),{},plane.value_or(0)};
        cell.reset();
        Observations data;
        std::size_t common{};
        // Community surveys may use different vertical references in one
        // chart. Only coverage and barriers are shared among those groups.
        while (more && keys.integer(0)==id && !stop.stop_requested()) {
            source.datum = keys.text(1);
            data.polygons.resize(common);
            data.points.clear();
            do {
                record.bind(1,keys.integer(2));
                if (!record.row()) throw std::runtime_error("Missing depth record");
                ChartFeature f;
                f.sourceType = record.text(0);
                if (!record.null(1)) f.attributes.emplace_back(f.sourceType=="M_COVR" ? "CATCOV" :
                    f.sourceType=="DEPCNT" ? "VALDCO" : "DRVAL1",record.real(1));
                if (!record.null(2)) f.attributes.emplace_back("DRVAL2",record.real(2));
                if (record.bytes(3).size() > (8u<<20)) throw std::length_error("Oversized depth geometry");
                f.geometry = record.blob(3);
                record.reset();
                data.add(f,knots.center().x,stop,&window);
                more = keys.row();
            } while (more && keys.integer(0)==id && keys.textView(1)==source.datum && !stop.stop_requested());
            if (source.datum.empty()) {
                common = data.polygons.size();
                // A fine community chart can add a pier without adding
                // any soundings. Its land mask still applies on its own.
                if ((more && keys.integer(0)==id) || !tile.interpolatedSources ||
                    std::ranges::none_of(data.polygons, [](const auto& p) { return p.kind == Polygon::Kind::land; })) continue;
            }
            std::ranges::sort(data.points,{},&Observation::x);
            harbor::sampleChartedWater(knots,step,data.polygons,data.points,
                [&](std::size_t i, harbor::ChartedWaterDepth water) {
                    if (relative) {
                        const auto old = tile.sampleSource(i);
                        if (source.datum != "S57:24" || tile.elevations[i] == HeightTile::noData ||
                            tile.classification[i] == TerrainSurface::drying || old >= tile.contributions.size() ||
                            !landModel(tile.contributions[old].source)) return;
                        source.plane = tile.displayElevation(i);
                    }
                    shore.record(i, water, source.plane, relative);
                    if (relative && water.unsurveyed) {
                        estimates[i] = {};
                        return;
                    }
                    auto depth = water.observation;
                    using Evidence = PackedEstimate::Evidence;
                    source.evidence = depth ? Evidence::observation : Evidence::range;
                    // A small island or pier can fall between all of the
                    // parent grid's knots. Close its submerged footprint at
                    // the chart plane, without inferring a structure height.
                    if (!relative && water.land && tile.sampleSource(i) < tile.interpolatedSources &&
                        tile.elevations[i] != HeightTile::noData) {
                        const auto z = tile.displayElevation(i);
                        if (z >= source.plane && tile.classification[i] == TerrainSurface::land) {
                            estimates[i] = {};
                            return;
                        }
                        source.evidence = Evidence::land;
                        source.height = std::max(source.plane, z);
                        estimates[i] = source;
                        return;
                    }
                    if (source.datum.empty()) return;
                    // Over an inland water surface even a broader charted
                    // band adds information. Keep the tighter limit where
                    // the underlying DEM can already represent a seabed.
                    const double maximumBand = relative ? 20 : 10;
                    if (!depth && water.shallow && water.deep && *water.deep - *water.shallow <= maximumBand) {
                        const auto fits = [&](double height) {
                            const auto d = source.plane - height;
                            return d >= *water.shallow && d <= *water.deep;
                        };
                        const auto& prior = estimates[i];
                        if (prior.evidence == Evidence::observation && prior.datum == source.datum &&
                            (!relative || prior.fingerprint == source.fingerprint) &&
                            prior.plane == source.plane && fits(prior.height)) return;
                        if (tile.classification[i] == TerrainSurface::water && fits(tile.displayElevation(i))) {
                            // Even offshore, the retained bed needs the chart
                            // plane for depth coloring after grid refinement.
                            shore.retainedWater[i] = true;
                            estimates[i] = {};
                            return;
                        }
                        depth = (*water.shallow + *water.deep) * .5;
                    }
                    // A wide depth band or a dredged area with just a
                    // lower bound still represents water on a land DEM.
                    // Show its shallow bound rather than a false island.
                    if (relative && !depth && water.shallow) depth = water.shallow;
                    // Later (more detailed) cells can also mask coarse data.
                    if (!depth || !std::isfinite(*depth) || *depth<0 || *depth>12000) {
                        if (estimates[i].fingerprint!=source.fingerprint) estimates[i]={};
                        return;
                    }
                    source.height=source.plane-*depth;
                    estimates[i]=source;
                },stop,relative);
        }
    }
}
} // namespace

std::shared_ptr<const HeightTile> applyChartDepths(const std::filesystem::path& database,
    std::shared_ptr<const HeightTile> tile, std::stop_token stop) {
    if (!tile || tile->id.zoom < 11) return tile;
    if (tile->id.zoom == 11 && std::ranges::none_of(tile->contributions, landModel,
                                                   &TerrainSourceContribution::source)) return tile;
    const auto path = database.u8string();
    auto db = sqlite::open(reinterpret_cast<const char*>(path.c_str()),SQLITE_OPEN_READONLY);
    sqlite::execute(db.get(),"PRAGMA trusted_schema=OFF; PRAGMA query_only=ON; PRAGMA cache_size=-256");
    std::vector<PackedEstimate> estimates(tile->elevations.size());
    ChartShore shore;
    readDepthWindow(db.get(),*tile,estimates,shore,stop);
    if (stop.stop_requested()) return {};
    std::shared_ptr<HeightTile> output;
    for (std::size_t i=0;i<estimates.size();++i) {
        const auto& sample=estimates[i];
        if (sample.fingerprint.empty() || tile->classification[i]==TerrainSurface::drying) continue;
        const auto old=tile->sampleSource(i);
        if (!acceptsChartDepth(*tile, old, sample.evidence != PackedEstimate::Evidence::range)) continue;
        if (!output) {
            output=std::make_shared<HeightTile>(*tile);
            if (output->sampleSources.empty())
                for (std::size_t j=0;j<estimates.size();++j) output->sampleSources.push_back(tile->sampleSource(j));
        }
        auto& entries=output->contributions;
        auto entry=std::ranges::find_if(entries,[&](const auto& c) {
            return c.generation==sample.fingerprint && c.datum==sample.datum;
        });
        if (entry==entries.end()) {
            if (entries.size()>=HeightTile::maximumContributors) continue;
            const auto label = sample.datum == "S57:24" ? "Chart relative relief " : "Chart ";
            entries.push_back({.source=label+sample.name,.generation=sample.fingerprint,.datum=sample.datum});
            entry=std::prev(entries.end());
        }
        if (old<entries.size() && entries[old].sampleCount) --entries[old].sampleCount;
        output->sampleSources[i]=static_cast<std::uint8_t>(entry-entries.begin());
        ++entry->sampleCount;
        output->setDisplayElevation(i, sample.height);
        if (sample.plane && output->shorePlanes.empty()) output->shorePlanes.resize(estimates.size());
        if (!output->shorePlanes.empty()) output->shorePlanes[i] = static_cast<float>(sample.plane);
        output->classification[i]=sample.evidence == PackedEstimate::Evidence::land ?
            TerrainSurface::land : TerrainSurface::water;
    }
    const bool changedDepths = bool(output);
    shore.apply(*tile, output);
    if (!changedDepths) return output ? output : tile;
    output->provenance.source=tile->provenance.source.text()+" / chart depths";
    output->provenance.datumStatus=TerrainDatumStatus::approximate;
    output->provenance.uncertaintyMetres=-1;
    output->maximumError=std::max(tile->maximumError,terrainGeometricError(*output));
    return output;
}
#endif

// The regional DEM ends at level 12. At finer levels, sample its original
// triangles directly, including the halo. A standalone pack needs no raw
// world grid, and portions outside the chart retain the regional heights.
std::shared_ptr<const HeightTile> refinePackedTerrain(const HeightTile& parent, TerrainTileId id) {
    if (!validTerrainTileId(id) || id.zoom <= parent.id.zoom || !validTerrainTileId(parent.id)) return {};
    const int scale = 1 << (id.zoom - parent.id.zoom);
    if (id.x / scale != parent.id.x || id.y / scale != parent.id.y) return {};
    auto tile = std::make_shared<HeightTile>(parent);
    tile->id = id;
    // Shore proximity and references are resampled from the chart at the
    // new lattice positions. A parent's grid indices no longer apply.
    tile->shoreDistances.clear();
    tile->shorePlanes.clear();
    tile->interpolatedSources = static_cast<std::uint8_t>(tile->contributions.size());
    tile->sampleSources.resize(tile->elevations.size());
    for (auto& contribution : tile->contributions) contribution.sampleCount = 0;
    constexpr auto index = HeightTile::sampleIndex;
    constexpr int n = HeightTile::intervals;
    for (int y = -1; y <= n + 1; ++y) for (int x = -1; x <= n + 1; ++x) {
        const double u = ((id.x % scale) * n + x) / double(scale);
        const double v = ((id.y % scale) * n + y) / double(scale);
        const int a = int(std::floor(u)), b = int(std::floor(v));
        const auto nearest = index(int(std::floor(u+.5)), int(std::floor(v+.5)));
        const auto i = index(x,y);
        tile->classification[i] = parent.classification[nearest];
        const auto source = parent.sampleSource(nearest);
        tile->sampleSources[i] = source;
        if (source < tile->contributions.size()) ++tile->contributions[source].sampleCount;
        const bool lower = u-a + v-b > 1;
        const auto p = parent.displayElevation(index(a+lower,b+lower));
        const auto q = parent.displayElevation(index(a+1,b));
        const auto r = parent.displayElevation(index(a,b+1));
        if (p == HeightTile::noData || q == HeightTile::noData || r == HeightTile::noData) {
            tile->setDisplayElevation(i, parent.displayElevation(nearest));
        } else {
            const double wq = lower ? b+1-v : u-a;
            const double wr = lower ? a+1-u : v-b;
            tile->setDisplayElevation(i, p + (q-p)*wq + (r-p)*wr);
        }
    }
    tile->maximumError = terrainGeometricError(*tile);
    return tile;
}

std::shared_ptr<const HeightTile> applyInstalledDepths(std::shared_ptr<const HeightTile> tile, std::stop_token stop) {
#ifdef BBN_HAS_FEATURE_DATABASE
    if (!tile || tile->id.zoom<11 || tile->id.zoom>ChartSurface::depthZoom) return tile;
    const auto area=terrainTileBounds(tile->id);
    const auto lo=toGeographic({area.west,area.south}), hi=toGeographic({area.east,area.north});
    for (const auto& root : packRoots()) {
        if (!root.parent_path().filename().string().ends_with("-3d") ||
            !packIntersects(root,lo.longitude,lo.latitude,hi.longitude,hi.latitude)) continue;
        const auto file=root/terrainStoreCacheDirectory/"depths.sqlite";
        if (!std::filesystem::is_regular_file(file)) continue;
        try {
            tile=applyChartDepths(file,tile,stop);
            if (!tile || stop.stop_requested()) return {};
        } catch (const std::exception&) {
            if (stop.stop_requested()) return {};
            terrain_trace::instant("packed_depth_unavailable",tile->id);
        }
    }
#else
    (void)stop;
#endif
    return tile;
}

} // namespace chart
