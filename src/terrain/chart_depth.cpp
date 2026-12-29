/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/chart_surface.hpp"
#include "terrain/packed_depth.hpp"
#include "terrain/lake_outlines.hpp"
#include "terrain/terrain_store.hpp"
#include "charts/pack_roots.hpp"
#include "charts/chart_plan.hpp"
#include "charts/pack_inventory.hpp"
#include "cache/cache_paths.hpp"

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

#ifdef CHART_API_HAS_FEATURE_DATABASE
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
bool coarseSource(const SharedName& name) {
    return name.starts_with("GEBCO") || name.starts_with("ETOPO") || isLandModel(name);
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
    std::array<bool, HeightTile::side * HeightTile::side> waterMask{};
    std::array<bool, HeightTile::side * HeightTile::side> localOrigin{};
    std::array<bool, HeightTile::side * HeightTile::side> retainedWater{};
    LakeConstraints constraints{};

    void record(std::size_t i, const harbor::ChartedWaterDepth& water, double plane = 0, bool inland = false) {
        retainedWater[i] = false;
        localOrigin[i] = inland;
        // Only an explicit wet polygon supplies material. Chart coverage
        // alone also includes dry ground and gaps between depth areas.
        waterMask[i] = inland && (water.inland || water.unsurveyed || water.shallow.has_value());
        planes[i] = static_cast<float>(plane);
        distances[i] = static_cast<std::int8_t>(water.land ? water.shoreDistance : -water.shoreDistance);
    }

    void apply(const HeightTile& tile, std::shared_ptr<HeightTile>& result) const {
        for (std::size_t i = 0; i < distances.size(); ++i) {
            // The bed can be unknown even when the water outline is known.
            // A mask changes neither elevation nor sample attribution.
            const int d = distances[i];
            if ((!d && !retainedWater[i] && !waterMask[i] && !localOrigin[i]) || tile.elevations[i] == HeightTile::noData ||
                !acceptsChartDepth(tile, tile.sampleSource(i), true)) continue;
            if (waterMask[i] && (result ? *result : tile).classification[i] == TerrainSurface::land) {
                if (!result) result = std::make_shared<HeightTile>(tile);
                result->classification[i] = TerrainSurface::water;
            }
            const auto& classified = result ? *result : tile;
            // A chart gap, wall or excluded datum can interrupt either
            // material. Keep its height and class, but project it in the
            // same coordinate frame to avoid a lake-level spike.
            const bool agrees = classified.classification[i] == (d > 0 ? TerrainSurface::land : TerrainSurface::water);
            if (!agrees && !localOrigin[i]) continue;
            const bool edge = d && agrees && classified.shoreDistance(i) != std::abs(d);
            if (!edge && classified.shorePlane(i) == planes[i]) continue;
            if (!result) result = std::make_shared<HeightTile>(tile);
            if (edge) {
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
             const Bounds* window = nullptr, std::optional<Polygon::Kind> mask = {}) {
        const auto outside = [&](Point p) {
            return window && (p.x < window->west || p.x > window->east ||
                              p.y < window->south || p.y > window->north);
        };
        const auto& type = feature.sourceType;
        const auto number = [&](std::string_view name) { return chartNumber(chartAttribute(feature, {name})); };
        // Do not interpolate across a local change of sounding datum.
        if (!mask && type == "M_SDAT") {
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
        // OSEA encodes multiple paths as a geometry collection. Only
        // polygon components can establish an inland footprint.
        if (kind != wkbPolygon && kind != wkbMultiPolygon) {
            if ((!mask && type != "LNDARE") || kind != wkbGeometryCollection || geometry->IsEmpty()) return;
            for (auto part : *geometry->toGeometryCollection())
                if (wkbFlatten(part->getGeometryType()) != wkbPolygon) return;
        }
        Polygon polygon{};
        if (mask) {
            polygon.kind = *mask;
        } else if (type == "M_COVR") {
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
#ifdef CHART_API_HAS_FEATURE_DATABASE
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
#ifdef CHART_API_HAS_FEATURE_DATABASE
    // A paired regional archive controls its own coverage and fallback.
    // Only unpaired vectors need the additional world-grid replay path.
    // Replaying again outside a paired archive can change a tidal shore.
    const auto installed = packRoots();
    auto roots = vectorPackRoots();
    std::erase_if(roots,[&](const auto& root) {
        const auto relief = root.parent_path().filename().string() + "-3d";
        return std::ranges::any_of(installed,[&](const auto& dir) {
            return dir.parent_path().filename() == relief;
        });
    });
#endif
    for (const auto& chart : charts) {
        if (!chart || !chart->atlas || chart->rasterPage) continue;
        const auto bounds = chart->meshPage ? chart->meshPage->region : chart->bounds;
        if (!bounds.valid()) continue;
        std::shared_ptr<ChartDepth> depth;
#ifdef CHART_API_HAS_FEATURE_DATABASE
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
        std::filesystem::path index;
#ifdef CHART_API_HAS_FEATURE_DATABASE
        if (chart->generation) {
            const auto root = chart->generation->featureDatabase().parent_path();
            if (std::ranges::find(roots,root) != roots.end()) index = root/"depths.sqlite";
        }
#endif
        cells_.push_back({chart, bounds, std::move(depth), std::move(index)});
    }
}

std::filesystem::path ChartSurface::depthIndex(TerrainTileId id) const {
    if (id.zoom < 12 || id.zoom > depthZoom) return {};
    const auto area = footprint(id);
    for (auto it=cells_.rbegin();it!=cells_.rend();++it) {
        if (it->depthIndex.empty()) continue;
        const auto local = localArea(area,it->bounds);
        if (!it->bounds.intersects(local)) continue;
        if (it->owner->packClipped && !coverageContains(*it->owner,local.center())) continue;
        return it->depthIndex;
    }
    return {};
}

void ChartSurface::applyDepths(const HeightTile& tile, Bounds area, const Mask& mask,
                               std::shared_ptr<HeightTile>& result, std::stop_token stop,
                               const std::filesystem::path& indexedPack) const {
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (!tile.interpolatedSources && !tile.contributions.empty() &&
        std::ranges::none_of(tile.contributions, coarseSource, &TerrainSourceContribution::source)) return;
    const double step = std::ldexp(worldWidth / HeightTile::intervals, -tile.id.zoom);
    struct Estimate { const Chart* source{}; double z{}; TerrainSurface surface{TerrainSurface::water}; };
    std::array<Estimate, HeightTile::side * HeightTile::side> estimates{};
    ChartShore shore;
    // The pack will replay these observations through its spatial index.
    // A second feature cache for the whole cell can block visible tiles
    // while charts occupy the resident budget. Keep other revisions live.
    const auto indexedFeatures = indexedPack.empty() ? std::filesystem::path{} : indexedPack / "features.sqlite";
    for (const auto& cell : cells_) {
        if (!cell.depth || cell.owner->generation->featureDatabase() == indexedFeatures) continue;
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
    (void)tile; (void)area; (void)mask; (void)result; (void)stop; (void)indexedPack;
#endif
}

#ifdef CHART_API_HAS_FEATURE_DATABASE
namespace {
struct PackedEstimate {
    std::string name, fingerprint, datum;
    double plane{};
    double height{};
    enum class Evidence { range, observation, land, lakeGrid } evidence{};
    double maximumDepth{};
    bool relative{};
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

// OSEA geography-only cells have no rows in the depth R-tree. The vector
// pack still carries both the inland feature and its wet clipping mask.
// Require their intersection so a centreline, a name or offshore UNSARE
// alone cannot turn a bank or island into water.
void readInlandMask(const std::filesystem::path& root, FeatureStore& features, const HeightTile& tile,
                    std::span<const PackedEstimate> estimates, ChartShore& shore, std::stop_token stop) {
    if (!root.parent_path().filename().string().starts_with("osea-")) return;
    const auto eligible = [&](std::size_t i) {
        return tile.elevations[i] > 0 && tile.classification[i] == TerrainSurface::land &&
               estimates[i].fingerprint.empty() && acceptsChartDepth(tile, tile.sampleSource(i), true);
    };
    std::size_t first{};
    while (first < estimates.size() && !eligible(first)) ++first;
    if (first == estimates.size()) return;
    const auto nw = terrainTileSample(tile.id,-1,-1);
    const auto se = terrainTileSample(tile.id,HeightTile::intervals+1,HeightTile::intervals+1);
    const Bounds knots{nw.x,se.y,se.x,nw.y};
    const auto step = std::ldexp(worldWidth / HeightTile::intervals,-tile.id.zoom);
    const auto lo = toGeographic({knots.west,knots.south});
    const auto hi = toGeographic({knots.east,knots.north});
    const FeatureQueryExtent extent{lo.longitude,lo.latitude,hi.longitude,hi.latitude};
    const Bounds view{extent.west,extent.south,extent.east + (extent.east < extent.west ? 360 : 0),extent.north};
    const auto cells = packInventory(root)->candidates("installed",view,ChartProvider::openseamap,InventoryCoverage::bounds);
    // OSEA cells have rectangular footprints. Select a band at each
    // knot, including dry holes in fine cells and the halo across a seam.
    constexpr auto side = HeightTile::side;
    std::array<unsigned,side * side> finest{};
    for (const auto& candidate : cells) {
        for (const auto& b : candidate.cell.coverage) {
            const auto sw = nearestWorldCopy(toProjected({b.west,b.south}),knots.center().x);
            const auto ne = nearestWorldCopy(toProjected({b.east,b.north}),knots.center().x);
            for (int y=0; y<side; ++y) {
                const auto northing = knots.north - step * y;
                if (northing < sw.y || northing > ne.y) continue;
                for (int x=0; x<side; ++x) {
                    const auto easting = knots.west + step * x;
                    if (easting < sw.x || easting > ne.x) continue;
                    auto& band = finest[y * side + x];
                    band = std::max(band,candidate.cell.usageBand);
                }
            }
        }
    }
    for (const auto& candidate : cells) {
        const auto& cell = candidate.cell;
        if (stop.stop_requested()) return;
        if (std::ranges::find(finest,cell.usageBand) == finest.end()) continue;
        const DatasetVersionRef version{cacheRecordPath(root,cell.source),cell.member,cell.fingerprint};
        Observations data;
        constexpr std::array<std::string_view,3> inland{"osea:Lake","osea:River","osea:Canal"};
        constexpr std::array<std::string_view,1> wet{"osea:UnsurveyedArea"};
        if (!features.visitVersionSpatialRecords(version,extent,inland,[&](std::size_t,const ChartFeature& f) {
                data.add(f,knots.center().x,stop,nullptr,Polygon::Kind::coverage);
            },stop) || data.polygons.empty()) continue;
        if (!features.visitVersionSpatialRecords(version,extent,wet,[&](std::size_t,const ChartFeature& f) {
                if (!f.scaleMinimum) data.add(f,knots.center().x,stop,nullptr,Polygon::Kind::unsurveyed);
            },stop)) continue;
        harbor::sampleChartedWater(knots,step,data.polygons,{},[&](std::size_t i, harbor::ChartedWaterDepth water) {
            if (water.unsurveyed && finest[i] == cell.usageBand && eligible(i))
                shore.record(i,water,tile.displayElevation(i),true);
        },stop);
    }
}

// Replay only records intersecting this tile and its interpolation margin.
// The query sorts integer keys, leaving large WKB blobs out of the sorter.
void readDepthWindow(sqlite3* db, FeatureStore& features, const HeightTile& tile, std::span<PackedEstimate> estimates,
                     ChartShore& shore, bool inlandRegion, std::stop_token stop, const LandSupport* support) {
    const auto nw = terrainTileSample(tile.id,-1,-1);
    const auto se = terrainTileSample(tile.id,HeightTile::intervals+1,HeightTile::intervals+1);
    const Bounds knots{nw.x,se.y,se.x,nw.y};
    const auto step = std::ldexp(worldWidth / HeightTile::intervals,-tile.id.zoom);
    const auto hasLandModel = std::ranges::any_of(tile.contributions, isLandModel, &TerrainSourceContribution::source);
    const auto margin = harbor::chartedWaterRadius(step, hasLandModel) + 2 * step;
    const Bounds window{knots.west-margin,knots.south-margin,knots.east+margin,knots.north+margin};
    const auto lo = toGeographic({window.west,window.south});
    const auto hi = toGeographic({window.east,window.north});
    // Keep both scans indexable when the halo wraps around the date line.
    // UNION also handles geometries whose envelope spans both halves.
    const bool wrap = lo.longitude > hi.longitude;
    const std::string scan = R"(
        SELECT s.cell,d.name,s.id FROM bounds b CROSS JOIN shapes s ON s.id=b.id JOIN datums d ON d.id=s.datum
        WHERE b.w<=? AND b.e>=? AND b.s<=? AND b.n>=? )";
    sqlite::Statement keys(db,scan + (wrap ? "UNION " + scan : "") + "ORDER BY 1,2,3");
    keys.bind(1,wrap ? 180.0 : hi.longitude); keys.bind(2,lo.longitude);
    keys.bind(3,hi.latitude); keys.bind(4,lo.latitude);
    if (wrap) {
        keys.bind(5,hi.longitude); keys.bind(6,-180.0);
        keys.bind(7,hi.latitude); keys.bind(8,lo.latitude);
    }
    sqlite::Statement record(db,"SELECT kind,ordinal FROM shapes WHERE id=?");
    sqlite::Statement cell(db,"SELECT name,fingerprint,plane,datum,source,member FROM cells WHERE id=?");
    bool more = keys.row();
    while (more && !stop.stop_requested()) {
        const auto id = keys.integer(0);
        cell.bind(1,id);
        if (!cell.row()) throw std::runtime_error("Missing depth cell");
        std::optional<double> plane;
        if (!cell.null(2)) plane = cell.real(2);
        const bool greatLakes = cell.textView(3) == "S57:25";
        if (greatLakes) plane = lakeReference(cell.textView(0),plane);
        // A local sounding reference does not identify an absolute plane.
        // Use relative relief only on a land DEM, which represents the
        // surface of inland water. Never subtract it from bathymetry.
        const bool localDatum = !plane && cell.textView(3) == "S57:24";
        const bool relative = localDatum && hasLandModel;
        // Low water (13) is also a possible coastal datum. Limit its
        // relative interpretation to the inland pack (e.g. Champlain).
        const bool unresolved = !plane && (greatLakes || localDatum || (inlandRegion && cell.textView(3) == "S57:13"));
        if (!relative && ((!plane && !unresolved) || tile.id.zoom < 12)) {
            cell.reset();
            do { more = keys.row(); } while (more && keys.integer(0)==id && !stop.stop_requested());
            continue;
        }
        PackedEstimate source{cell.text(0),cell.text(1),{},plane.value_or(0)};
        const DatasetVersionRef version{cell.text(4),cell.text(5),source.fingerprint};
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
                auto kind = static_cast<DepthKind>(record.integer(0));
                auto ordinal = record.integer(1);
                record.reset();
                if (ordinal < 0) throw std::runtime_error("Invalid chart depth ordinal");
                if (unresolved && !hasLandModel && (kind == DepthKind::sounding || kind == DepthKind::contour)) {
                    more = keys.row();
                    continue;
                }
                auto feature = features.recordAtOrdinal(version,static_cast<std::size_t>(ordinal));
                if (!feature || feature->geometry.empty() || feature->geometry.size() > (8u<<20))
                    throw std::runtime_error("Unavailable chart depth geometry");
                // The v5 index groups local datum exclusions with UNSARE.
                // The retained source record distinguishes them from water.
                const bool exclusion = kind == DepthKind::unsurveyed && feature->sourceType == "M_SDAT";
                feature->sourceType = std::string(depthKindName(kind));
                if (kind == DepthKind::coverage && source.name.starts_with("openseamap:"))
                    feature->attributes.insert(feature->attributes.begin(), FeatureAttribute{"CATCOV",1.0});
                data.add(*feature,knots.center().x,stop,&window,
                         exclusion ? std::optional{Polygon::Kind::barrier} : std::nullopt);
                more = keys.row();
            } while (more && keys.integer(0)==id && keys.textView(1)==source.datum && !stop.stop_requested());
            if (source.datum.empty()) {
                common = data.polygons.size();
                // A fine community chart can add a pier without adding
                // any soundings. Its land mask still applies on its own.
                if ((more && keys.integer(0)==id) || !tile.interpolatedSources ||
                    std::ranges::none_of(data.polygons, [](const auto& p) { return p.kind == Polygon::Kind::land; })) continue;
            }
            if ((greatLakes || unresolved) && std::ranges::any_of(data.polygons, [&](const auto& p) {
                    return p.kind == Polygon::Kind::land && p.bounds.intersects(knots);
                })) {
                // Pack v5 retains these features in the vector store. They
                // have no depth and therefore no row in the depth R-tree.
                constexpr std::array<std::string_view,3> types{"LAKARE","RIVERS","CANALS"};
                const auto sw = toGeographic({knots.west,knots.south});
                const auto ne = toGeographic({knots.east,knots.north});
                features.visitVersionSpatialRecords(version,{sw.longitude,sw.latitude,ne.longitude,ne.latitude},
                    types,[&](std::size_t,const ChartFeature& f) {
                        data.add(f,knots.center().x,stop,nullptr,Polygon::Kind::inland);
                    },stop);
            }
            std::ranges::sort(data.points,{},&Observation::x);
            harbor::sampleChartedWater(knots,step,data.polygons,data.points,
                [&](std::size_t i, harbor::ChartedWaterDepth water) {
                    // General overview mainland may contain entire unmapped
                    // lakes. Preserve detailed islands, exclusions, depth
                    // bounds and unsurveyed polygons on the finer grid.
                    if (water.barrier || (water.land && !(greatLakes && source.name.starts_with("US2"))))
                        shore.constraints[i] = LakeConstraint::blocked;
                    else if (water.inland || water.unsurveyed || water.shallow || water.observation)
                        shore.constraints[i] = LakeConstraint::water;
                    if (water.inland) {
                        // A nearby lake need not share the main lake's
                        // reference. Do not raise it to that plane.
                        estimates[i] = {};
                        shore.record(i,water,tile.displayElevation(i),true);
                        return;
                    }
                    const auto old = tile.sampleSource(i);
                    const bool onLandModel = unresolved && old < tile.contributions.size() &&
                                             isLandModel(tile.contributions[old].source);
                    // The child inherits the nearest source label, but its
                    // elevation is interpolated from three parent samples.
                    // Where land DEM and global bathymetry meet it can be
                    // labelled GEBCO even when it contains the lake surface.
                    const bool mixed = greatLakes && support && (*support)[i] && old < tile.interpolatedSources &&
                        tile.elevations[i] > 0 && tile.contributions[old].source.starts_with("GEBCO");
                    if (unresolved && !(relative && source.datum == "S57:24" && onLandModel)) {
                        if (tile.elevations[i] <= 0 || (tile.classification[i] != TerrainSurface::land &&
                            !(tile.classification[i] == TerrainSurface::water && (onLandModel || mixed)))) return;
                        // A river's reference can slope along the reach.
                        // Render supported depths below the local DEM water
                        // surface without assigning an absolute chart level.
                        const bool channel = greatLakes && source.datum == "S57:25" && (onLandModel || mixed);
                        if (channel || (onLandModel && source.datum == "S57:13" && water.observation)) {
                            using Evidence = PackedEstimate::Evidence;
                            auto depth = water.observation;
                            source.evidence = Evidence::observation;
                            // Mixed river samples can carry the global bed's
                            // label even when their height includes a bank.
                            // Use narrow depth bands only where the chart
                            // resolves the channel and no finer fix is lost.
                            if (!depth && water.shallow && water.deep && *water.deep - *water.shallow <= 10 &&
                                (estimates[i].fingerprint.empty() || estimates[i].evidence != Evidence::observation)) {
                                depth = (*water.shallow + *water.deep) * .5;
                                source.evidence = Evidence::range;
                            }
                            if (water.land && mixed && !source.name.starts_with("US2")) {
                                source.evidence = Evidence::land;
                                depth = 0;
                            }
                            if (depth && *depth >= 0 && *depth <= 12000) {
                                source.relative = true;
                                source.plane = tile.displayElevation(i);
                                source.height = source.plane - *depth;
                                estimates[i] = source;
                                shore.record(i, water, source.plane, true);
                                return;
                            }
                        }
                        // Keep any existing charted bed. Do not project a
                        // single lake level along a river or across a lock.
                        if (water.land || water.unsurveyed ||
                            (water.shallow && estimates[i].evidence == PackedEstimate::Evidence::land))
                            estimates[i] = {};
                        if (estimates[i].fingerprint.empty())
                            shore.record(i, water, tile.displayElevation(i), true);
                        return;
                    }
                    if (relative) {
                        if (tile.elevations[i] == HeightTile::noData || tile.classification[i] == TerrainSurface::drying)
                            return;
                        source.relative = true;
                        source.plane = tile.displayElevation(i);
                    }
                    // Mere coastal coverage cannot revoke an inland
                    // polygon. Explicit land, exclusions and usable
                    // coastal depths still replace the earlier evidence.
                    if (shore.waterMask[i] && !relative && !greatLakes && !water.land && !water.barrier &&
                        !water.observation && !(water.shallow && water.deep && *water.deep - *water.shallow <= 10)) {
                        if (water.unsurveyed) estimates[i] = {};
                        return;
                    }
                    shore.record(i, water, source.plane, relative || greatLakes);
                    if ((relative || greatLakes) && water.unsurveyed) {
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
                    if (!depth && water.shallow && water.deep &&
                        (greatLakes || *water.deep - *water.shallow <= maximumBand)) {
                        const auto fits = [&](double height) {
                            const auto d = source.plane - height;
                            return d >= *water.shallow && d <= *water.deep;
                        };
                        const auto& prior = estimates[i];
                        if (prior.evidence == Evidence::observation && prior.datum == source.datum &&
                            (!relative || prior.fingerprint == source.fingerprint) &&
                            prior.plane == source.plane && fits(prior.height)) return;
                        if (!mixed && tile.classification[i] == TerrainSurface::water && fits(tile.displayElevation(i))) {
                            // Even offshore, the retained bed needs the chart
                            // plane for depth coloring after grid refinement.
                            shore.retainedWater[i] = true;
                            estimates[i] = {};
                            return;
                        }
                        if (*water.deep - *water.shallow <= maximumBand) {
                            depth = (*water.shallow + *water.deep) * .5;
                        } else if (mixed || (old < tile.contributions.size() && isLandModel(tile.contributions[old].source) &&
                                            tile.elevations[i] > 0)) {
                            // A land DEM reports the lake surface. Keep the
                            // chart bounds to screen the underlying world
                            // bathymetry after all finer cells have voted.
                            source.evidence = Evidence::lakeGrid;
                            source.height = *water.shallow;
                            source.maximumDepth = *water.deep;
                            estimates[i] = source;
                            return;
                        }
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
                },stop,unresolved && hasLandModel ? harbor::WaterSearch::local :
                       greatLakes && plane && hasLandModel ? harbor::WaterSearch::lake : harbor::WaterSearch::coastal);
        }
    }
}
} // namespace

std::shared_ptr<const HeightTile> applyChartDepths(const std::filesystem::path& database,
    std::shared_ptr<const HeightTile> tile, std::stop_token stop, const LandSupport* support,
    const LakeConstraints* constraints) {
    if (!tile || tile->id.zoom < 11) return applyLakeOutlines(std::move(tile),stop,constraints);
    if (tile->id.zoom == 11 && std::ranges::none_of(tile->contributions, isLandModel,
                                                   &TerrainSourceContribution::source)) return applyLakeOutlines(std::move(tile),stop,constraints);
    const auto path = database.u8string();
    auto db = sqlite::open(reinterpret_cast<const char*>(path.c_str()),SQLITE_OPEN_READONLY);
    sqlite::execute(db.get(),"PRAGMA trusted_schema=OFF; PRAGMA query_only=ON; PRAGMA cache_size=-256");
    std::vector<PackedEstimate> estimates(tile->elevations.size());
    ChartShore shore;
    if (constraints) shore.constraints = *constraints;
    sqlite::Statement schema(db.get(),"PRAGMA user_version");
    if (!schema.row() || schema.integer(0)!=5) throw std::runtime_error("Unsupported chart depth index");
    FeatureStore features(database.parent_path()/"features.sqlite", FeatureStore::Mode::readOnly);
    const bool inlandRegion = database.parent_path().parent_path().filename() == "noaa-lakes-rivers";
    readDepthWindow(db.get(),features,*tile,estimates,shore,inlandRegion,stop,support);
    if (!stop.stop_requested()) {
        try {
            readInlandMask(database.parent_path(),features,*tile,estimates,shore,stop);
        } catch (const ResourcePressure&) {
            throw;
        } catch (const std::exception&) {
            // Optional geography must not discard valid chart bathymetry.
            terrain_trace::instant("inland_mask_unavailable",tile->id);
        }
    }
    if (stop.stop_requested()) return {};
    std::shared_ptr<HeightTile> output;
    std::shared_ptr<const HeightTile> world;
    bool triedWorld{};
    for (std::size_t i=0;i<estimates.size();++i) {
        const auto& sample=estimates[i];
        if (sample.fingerprint.empty() || tile->classification[i]==TerrainSurface::drying) continue;
        const auto old=tile->sampleSource(i);
        if (!acceptsChartDepth(*tile, old, sample.evidence != PackedEstimate::Evidence::range)) continue;
        const TerrainSourceContribution* bed{};
        double height = sample.height;
        if (sample.evidence == PackedEstimate::Evidence::lakeGrid) {
            if (!triedWorld) {
                triedWorld = true;
                try {
                    if (auto base = installedWorldTerrain(tile->id)) world = refinePackedTerrain(*base,tile->id);
                } catch (const std::exception&) {
                    terrain_trace::instant("lake_grid_unavailable",tile->id);
                }
            }
            if (!world || world->elevations[i] == HeightTile::noData) continue;
            const auto index = world->sampleSource(i);
            if (index >= world->contributions.size()) continue;
            bed = &world->contributions[index];
            if (!bed->source.starts_with("GEBCO")) continue;
            height = world->displayElevation(i);
            const auto depth = sample.plane - height;
            if (depth < sample.height || depth > sample.maximumDepth) continue;
        }
        if (!output) {
            output=std::make_shared<HeightTile>(*tile);
            if (output->sampleSources.empty())
                for (std::size_t j=0;j<estimates.size();++j) output->sampleSources.push_back(tile->sampleSource(j));
        }
        auto& entries=output->contributions;
        auto entry=std::ranges::find_if(entries,[&](const auto& c) {
            if (bed) return c.source == bed->source && c.generation == bed->generation && c.datum == bed->datum;
            return c.generation==sample.fingerprint && c.datum==sample.datum;
        });
        if (entry==entries.end()) {
            if (entries.size()>=HeightTile::maximumContributors) continue;
            const auto label = sample.relative ? "Chart relative relief " : "Chart ";
            if (bed) {
                entries.push_back(*bed);
                entries.back().sampleCount = 0;
            } else entries.push_back({.source=label+sample.name,.generation=sample.fingerprint,.datum=sample.datum});
            entry=std::prev(entries.end());
        }
        if (old<entries.size() && entries[old].sampleCount) --entries[old].sampleCount;
        output->sampleSources[i]=static_cast<std::uint8_t>(entry-entries.begin());
        ++entry->sampleCount;
        output->setDisplayElevation(i, height);
        if (sample.plane && output->shorePlanes.empty()) output->shorePlanes.resize(estimates.size());
        if (!output->shorePlanes.empty()) output->shorePlanes[i] = static_cast<float>(sample.plane);
        output->classification[i]=sample.evidence == PackedEstimate::Evidence::land ?
            TerrainSurface::land : TerrainSurface::water;
    }
    const bool changedDepths = bool(output);
    shore.apply(*tile, output);
    if (!changedDepths) return applyLakeOutlines(output ? output : tile,stop,&shore.constraints);
    output->provenance.source=tile->provenance.source.text()+" / chart depths";
    output->provenance.datumStatus=TerrainDatumStatus::approximate;
    output->provenance.uncertaintyMetres=-1;
    output->maximumError=std::max(tile->maximumError,terrainGeometricError(*output));
    return applyLakeOutlines(std::move(output),stop,&shore.constraints);
}
#endif

// Sample the original world or regional triangles in memory, including the halo.
std::shared_ptr<const HeightTile> refinePackedTerrain(const HeightTile& parent, TerrainTileId id,
                                                      LandSupport* support) {
    if (!validTerrainTileId(id) || id.zoom <= parent.id.zoom || !validTerrainTileId(parent.id)) return {};
    const int scale = 1 << (id.zoom - parent.id.zoom);
    if (id.x / scale != parent.id.x || id.y / scale != parent.id.y) return {};
    std::array<bool,HeightTile::maximumContributors> land{};
    if (support) {
        support->fill(false);
        for (std::size_t i=0;i<parent.contributions.size() && i<land.size();++i)
            land[i] = isLandModel(parent.contributions[i].source);
    }
    const auto fromLand = [&](std::size_t i) {
        const auto source = parent.sampleSource(i);
        return source < land.size() && land[source];
    };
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
            if (support) {
                (*support)[i] = (1-wq-wr > 0 && fromLand(index(a+lower,b+lower))) ||
                                (wq > 0 && fromLand(index(a+1,b))) || (wr > 0 && fromLand(index(a,b+1)));
            }
        }
    }
    tile->maximumError = terrainGeometricError(*tile);
    return tile;
}

} // namespace chart
