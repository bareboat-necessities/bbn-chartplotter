/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Vertical datum handling of shaded relief. Fast, offline and deterministic:
// synthetic rasters, separation grids and a stand-in for NOAA VDatum.

#include "relief/enc_relief.hpp"
#include "charts/charts.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "relief/relief_loader.hpp"
#include "relief/relief_profile.hpp"
#include "relief/vdatum.hpp"
#include "relief/vertical_datum.hpp"
#include "relief_fixtures.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <numbers>
#include <numeric>
#include <optional>
#include <semaphore>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace {

using namespace relief_fixtures;
using chart::VerticalDatum;
using Kind = chart::ReliefRasterKind;

constexpr chart::Bounds tile{-200, -200, 200, 200};

const VerticalDatum& mllw() {
    static const auto datum = VerticalDatum::s57(12, "datum-tests");
    return datum;
}

const VerticalDatum& lowestAstronomicalTide() {
    static const auto datum = VerticalDatum::s57(23, "datum-tests");
    return datum;
}

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

bool near(double value, double expected, double tolerance) { return std::abs(value - expected) <= tolerance; }

double longitudeOf(double x) { return x / chart::metersPerDegree; }

double latitudeOf(double y) {
    constexpr double degree = std::numbers::pi / 180;
    return std::atan(std::sinh(y * degree / chart::metersPerDegree)) / degree;
}

chart::ReliefRaster raster(const std::filesystem::path& path, const VerticalDatum& datum, Kind kind = Kind::regional,
                           bool landOnly = false) {
    return {path, landOnly, kind, datum, path.stem().string(), "fixture"};
}

const chart::ReliefProvenance& provenance(const chart::ReliefMesh& mesh, std::string_view source) {
    const auto found = std::ranges::find(mesh.provenance, source, &chart::ReliefProvenance::source);
    require(found != mesh.provenance.end(), "The mesh did not record the provenance of " + std::string(source));
    return *found;
}

// Every vertex of the mesh at a grid node selected by `where` must be drawn
// and physically at expected(x, y).
template<class Where, class Expected>
void expectNodes(const chart::ReliefMesh& mesh, Where where, Expected expected, float tolerance,
                 const std::string& message) {
    std::size_t checked = 0;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const double x = mesh.origin.x + mesh.vertices[i].x, y = mesh.origin.y + mesh.vertices[i].y;
        if (!where(x, y)) continue;
        const auto value = static_cast<float>(expected(x, y));
        if (!near(mesh.vertices[i].elevation, value, tolerance) || !near(mesh.physical.at(i), value, tolerance)) {
            throw std::runtime_error(message + " at (" + std::to_string(x) + ", " + std::to_string(y) + "): drawn " +
                                     std::to_string(mesh.vertices[i].elevation) + ", physical " +
                                     std::to_string(mesh.physical[i]) + ", expected " + std::to_string(value));
        }
        ++checked;
    }
    require(checked > 10, message + ": too few vertices checked");
}

// --- The separation model -------------------------------------------------

void testIdentityAndSign() {
    // The EGM2008 zero lies 2 m above the chart datum's zero here.
    const auto model = constantModel(VerticalDatum::egm2008(), mllw(), 2.0);
    const auto up = model.separation(VerticalDatum::egm2008(), mllw(), 0.1, 0.1);
    require(up && near(up->meters, 2.0, 1e-9) && near(-10 + up->meters, -8, 1e-9),
            "A source whose zero is 2 m above the chart datum must turn -10 m into -8 m");
    require(near(up->uncertainty, std::hypot(0.05, 0.05), 1e-6) && !up->continued,
            "The separation must combine both surfaces' uncertainties");
    const auto down = model.separation(mllw(), VerticalDatum::egm2008(), 0.1, 0.1);
    require(down && near(down->meters, -2.0, 1e-9), "The reverse transformation must change sign");

    const chart::VerticalDatumModel none;
    const auto same = none.separation(mllw(), mllw(), 120, -40);
    require(same && same->meters == 0 && same->uncertainty == 0, "Equal datums must relate by identity anywhere");
    require(!none.separation(VerticalDatum::egm2008(), mllw(), 0, 0),
            "Without a grid, distinct datums must not be related by any constant");
    require(!model.separation(VerticalDatum::egm2008(), mllw(), 5, 5),
            "Outside its grid, the model must not extrapolate a separation");
    require(!model.separation(VerticalDatum::unknown("survey"), mllw(), 0, 0) &&
                !none.separation(VerticalDatum::unknown("a"), VerticalDatum::unknown("b"), 0, 0),
            "An undocumented datum must never be related to another");

    require(VerticalDatum::s57(12, "x").id == "S57:12" && VerticalDatum::s57(12, "x").name() == "MLLW" &&
                VerticalDatum::s57(23, "x").name() == "LAT",
            "S-57 VERDAT codes must name their datums");
    require(!VerticalDatum::s57(24, "x").known() && !VerticalDatum::s57(0, "x").known() &&
                !VerticalDatum::s57(31, "x").known() && VerticalDatum::s57(99, "a") != VerticalDatum::s57(99, "b"),
            "Local, missing and invalid VERDAT codes must be unknown datums of their own source");
}

void testDatumProviders(const std::filesystem::path& directory) {
    using chart::DatumAvailability;
    constexpr auto noaaAnswer = R"({"s_v_frame":"EGM1996","t_v_frame":"MLW","s_h_frame":"WGS84_G1674",
        "t_h_frame":"WGS84_G1674","t_v_unit":"m","t_v_elevation":"height","t_z":1.25,"uncertainty":"0.04",
        "epoch_in":"2010","epoch_out":"2011","modelVersion":"synthetic-1"})";
    const auto makeGrid = [](std::string name, double uncertainty, std::string provider) {
        const std::array<std::string, 1> surfaces{VerticalDatum::lat().id};
        auto grid = separationGrid(name, {-76, 40, -72, 44}, 2, 2, surfaces,
                                   [](std::size_t, double, double) { return -1.5; });
        grid.surfaces[0].uncertainty.assign(4, static_cast<float>(uncertainty));
        grid.provider = std::move(provider);
        grid.license = "permitted-test-license";
        grid.modelVersion = "2024.1";
        grid.modelEpoch = "2001–2019";
        grid.referenceEpoch = 2010;
        return grid;
    };
    auto overlap = makeGrid("overlap", 0.03, "overlapping local grid");
    overlap.horizontalFrame = "WGS84_G1674";
    overlap.surfaces.front().datum = VerticalDatum::mlw();
    auto local = std::make_shared<const chart::VerticalDatumModel>(std::vector{
        makeGrid("alpha", 0.2, "coarse local grid"), makeGrid("beta", 0.03, "precise local grid"), std::move(overlap)});
    unsigned sent{};
    const auto online = std::make_shared<chart::VdatumSeparations>(directory, 2,
        [&](const std::string& url, std::stop_token) -> std::string {
            ++sent;
            if (url.find("s_v_frame=NAVD88") != std::string::npos) {
                require(url.find("t_v_frame=MLW") != std::string::npos &&
                        url.find("s_h_frame=WGS84_G1674") != std::string::npos &&
                        url.find("epoch_in=2010") != std::string::npos &&
                        url.find("epoch_out=2010") != std::string::npos,
                        "The overlapping fixture must serve the local request");
                return R"({"s_v_frame":"NAVD88","t_v_frame":"MLW","s_h_frame":"WGS84_G1674","t_h_frame":"WGS84_G1674",
                    "t_v_unit":"m","t_v_elevation":"height","t_z":1.4,"uncertainty":0.04,
                    "epoch_in":"2010","epoch_out":"2010"})";
            }
            require(url.find("s_v_frame=EGM1996") != std::string::npos &&
                    url.find("t_v_frame=MLW") != std::string::npos &&
                    url.find("s_h_frame=WGS84_G1674") != std::string::npos &&
                    url.find("epoch_in=2010") != std::string::npos &&
                    url.find("epoch_out=2011") != std::string::npos,
                    "NOAA must receive distinct requested datums, a specific frame and epochs");
            return noaaAnswer;
        });
    const chart::VerticalDatumService service({online, local});
    chart::DatumTransformRequest request{};
    request.source = VerticalDatum::navd88();
    request.destination = VerticalDatum::lat();
    request.longitude = -74.2;
    request.latitude = 42.1;
    request.sourceEpoch = request.destinationEpoch = 2010;
    request.maximumUncertainty = 0.05;
    request.permitsLicense = [](std::string_view license) { return license == "permitted-test-license"; };
    auto result = service.transform(request);
    require(result.available() && result.provider == "precise local grid" && result.modelVersion == "2024.1" &&
            result.modelEpoch == "2001–2019" && result.interpolation == chart::DatumInterpolation::bilinear &&
            result.coverage && near(result.separation->meters, 1.5, 1e-6) && sent == 0,
            "The local model must meet required uncertainty and report provenance");
    request.sourceEpoch = 2011;
    require(service.transform(request).availability == DatumAvailability::incompatibleEpoch && sent == 0,
            "A local model must not claim verification at another reference epoch");
    request.sourceEpoch = 2010;
    request.permitsLicense = [](std::string_view) { return false; };
    require(service.transform(request).availability == DatumAvailability::licenseRestricted,
            "A source whose terms are not permitted must be rejected");
    request.permitsLicense = {};
    auto overlappingRequest = request;
    overlappingRequest.destination = VerticalDatum::mlw();
    overlappingRequest.horizontalFrame = "WGS84_G1674";
    overlappingRequest.allowNetwork = true;
    result = service.transform(overlappingRequest);
    require(result.available() && result.provider == "overlapping local grid" && sent == 0,
            "Service must prefer the local grid even when NOAA can answer the same request");
    request.source = VerticalDatum::egm96();
    request.destination = VerticalDatum::mlw();
    request.horizontalFrame = "WGS84_G1674";
    request.destinationEpoch = 2011;
    request.allowNetwork = false;
    require(service.transform(request).availability == DatumAvailability::offlineMiss && sent == 0,
            "Offline transformation must never send a NOAA request");
    request.allowNetwork = true;
    result = service.transform(request);
    require(result.available() && result.provider == "NOAA VDatum" && result.modelVersion == "synthetic-1" &&
            result.sourceEpoch == 2010 && result.destinationEpoch == 2011 &&
            near(result.separation->meters, 1.25, 1e-6) && sent == 1,
            "The signed NOAA height at source zero is the exact point's shift");
    chart::VdatumSeparations reopened(directory, 1, [&](const std::string&, std::stop_token) -> std::string {
        throw std::runtime_error("Unexpected network request");
    });
    request.allowNetwork = false;
    require(reopened.transform(request).available(), "Offline NOAA lookup must reuse the durable cached sample");
    request.maximumUncertainty = 0.01;
    require(reopened.transform(request).availability == DatumAvailability::accuracyUnavailable,
            "A cached reply must still meet the current uncertainty requirement");

    auto regional = request;
    regional.longitude = -76;
    regional.latitude = 38;
    regional.allowNetwork = true;
    regional.maximumUncertainty = 0.05;
    require(online->transform(regional).available() && sent == 2, "Expected one applicable regional reply");
    regional.allowNetwork = false;
    regional.maximumUncertainty = 0.01;
    const auto rejected = reopened.transform(regional);
    require(rejected.availability == DatumAvailability::accuracyUnavailable &&
            rejected.provenance.ends_with("#chesapeak_delaware"),
            "A later cache miss must preserve an earlier regional accuracy rejection");

    const auto blockedPath = directory / "blocked";
    chart::VdatumSeparations blocked(blockedPath, 1, [&](const std::string&, std::stop_token) {
        // The identity directory already exists after acquiring the request lock.
        const auto identity = std::filesystem::directory_iterator(blockedPath)->path();
        std::ofstream denied(identity / "points");
        require(static_cast<bool>(denied), "Could not block the publication directory");
        return std::string(noaaAnswer);
    });
    regional.allowNetwork = true;
    regional.maximumUncertainty = 0.05;
    const auto uncached = blocked.transform(regional);
    require(uncached.available() && near(uncached.separation->meters, 1.25, 1e-6),
            "A valid online conversion must survive a cache publication failure");

    request.destination = VerticalDatum::lat();
    require(reopened.transform(request).availability == DatumAvailability::unsupportedPair,
            "The NOAA adapter must reject unadvertised tidal frames");
    std::stop_source stop;
    stop.request_stop();
    request.stop = stop.get_token();
    require(reopened.transform(request).availability == DatumAvailability::cancelled,
            "A cancelled request must be reported before accessing a provider");

    std::atomic<unsigned> mlwSamples{}, mslSamples{};
    chart::VdatumSeparations tiles(directory, 2, [&](const std::string& url, std::stop_token) {
        if (url.find("s_v_frame=MLW&") != std::string::npos) {
            ++mlwSamples;
            return std::string(R"({"t_z":"-1.3","uncertainty":"0.05"})");
        }
        if (url.find("s_v_frame=LMSL&") != std::string::npos) {
            ++mslSamples;
            return std::string(R"({"t_z":"-0.5","uncertainty":"0.05"})");
        }
        require(url.find("s_v_frame=EGM2008&") != std::string::npos, "A tile requested the wrong surface");
        return std::string(R"({"t_z":"1","uncertainty":"0.03"})");
    });
    const auto tileLattice = [](const VerticalDatum& frame) {
        return chart::vdatumLattice(13, -74.25, 42.125, -74.20, 42.15, frame);
    };
    for (const auto& [frame, expected] : std::array{std::pair{VerticalDatum::mlw(), 2.3},
                                                   std::pair{VerticalDatum::msl(), 1.5}}) {
        const auto model = tiles.fetch(tileLattice(frame), {});
        const auto separation = model.separation(VerticalDatum::egm2008(), frame, -74.22, 42.14);
        require(separation && near(separation->meters, expected, 1e-6) && !separation->continued,
                "A tile must use the actual requested datum and its sign");
    }
    require(mlwSamples > 0 && mslSamples > 0 && !chart::VdatumSeparations::covers(tileLattice(VerticalDatum::lat())),
            "A tile must request each supported frame separately and decline unsupported frames");
}

void testGridModel() {
    // Spatially varying zeros are interpolated bilinearly: exact for planes.
    const std::array<std::string, 2> surfaces{"EGM2008", "S57:12"};
    const auto ramp = datumModel({separationGrid("ramp", {-1, -1, 1, 1}, 5, 5, surfaces,
        [](std::size_t s, double longitude, double latitude) {
            return s == 0 ? 0.5 + longitude : -1 + 0.5 * latitude;
        })});
    const auto varying = ramp.separation(VerticalDatum::egm2008(), mllw(), 0.3, -0.7);
    require(varying && near(varying->meters, 1.5 + 0.3 + 0.35, 1e-6), "A spatially varying separation was wrong");
    require(ramp.relates(VerticalDatum::egm2008(), mllw(), 0.5, 0.5, 2, 2) &&
                !ramp.relates(VerticalDatum::egm2008(), mllw(), 2, 2, 3, 3) &&
                !ramp.relates(VerticalDatum::navd88(), lowestAstronomicalTide(), -1, -1, 1, 1),
            "The model must relate datums only inside grids that hold both");

    // Undefined nodes are never filled in, so no partial weights are used.
    // Nodes a grid marks as continued are flagged in the separation.
    auto gapsGrid = separationGrid("gaps", {0, 0, 2, 2}, 3, 3, surfaces,
        [](std::size_t s, double longitude, double latitude) {
            return s == 0 && longitude == 2 && latitude == 0 ? std::nan("") : s == 0 ? 0.0 : -1.0;
        });
    gapsGrid.surfaces[1].continued.assign(9, 0);
    gapsGrid.surfaces[1].continued[0] = 1; // The north-west node.
    const auto gaps = datumModel({gapsGrid});
    const auto continued = gaps.separation(VerticalDatum::egm2008(), mllw(), 0, 2);
    require(continued && near(continued->meters, 1, 1e-6) && continued->continued,
            "A node the grid marks as continued must be flagged");
    require(!gaps.separation(VerticalDatum::egm2008(), mllw(), 1.9, 0.1),
            "A separation needing an undefined node must be unavailable");
    const auto inside = gaps.separation(VerticalDatum::egm2008(), mllw(), 1.5, 1.5);
    require(inside && !inside->continued && near(inside->meters, 1, 1e-6), "Defined nodes must not be flagged");

    // Overlapping grids are consulted in name order, not supply order.
    const auto alpha = constantModel(VerticalDatum::egm2008(), mllw(), 1, {-1, -1, 1, 1}, "alpha");
    const auto first = separationGrid("alpha", {-1, -1, 1, 1}, 3, 3, surfaces,
                                      [](std::size_t s, double, double) { return s == 0 ? 1.25 : 0.25; });
    const auto second = separationGrid("beta", {0, 0, 2, 2}, 3, 3, surfaces,
                                       [](std::size_t s, double, double) { return s == 0 ? 3.25 : 0.25; });
    const auto forward = datumModel({first, second});
    const auto backward = datumModel({second, first});
    const auto a = forward.separation(VerticalDatum::egm2008(), mllw(), 0.5, 0.5);
    const auto b = backward.separation(VerticalDatum::egm2008(), mllw(), 0.5, 0.5);
    const auto c = backward.separation(VerticalDatum::egm2008(), mllw(), 1.5, 1.5);
    require(a && b && near(a->meters, 1, 1e-9) && near(b->meters, 1, 1e-9) && c && near(c->meters, 3, 1e-9) &&
                forward.identity() == backward.identity() && alpha.identity() != forward.identity(),
            "Overlapping grids must resolve in name order whatever order they were supplied in");

    // The identity changes with any node, even under the same name.
    require(constantModel(VerticalDatum::egm2008(), mllw(), 2).identity() ==
                    constantModel(VerticalDatum::egm2008(), mllw(), 2).identity() &&
                constantModel(VerticalDatum::egm2008(), mllw(), 2).identity() !=
                    constantModel(VerticalDatum::egm2008(), mllw(), 2.001).identity() &&
                chart::VerticalDatumModel{}.identity() == "none",
            "The model identity must name its grids' contents");

    const auto valid = separationGrid("valid", {-1, -1, 1, 1}, 2, 2, surfaces,
                                      [](std::size_t, double, double) { return 0.5; });
    const auto edited = [&](auto edit) {
        auto grid = valid;
        edit(grid);
        return grid;
    };
    using Grid = chart::SeparationGrid;
    const std::vector<std::pair<std::string, Grid>> invalid{
        {"no name", edited([](Grid& g) { g.name.clear(); })},
        {"unknown pivot", edited([](Grid& g) { g.pivot = VerticalDatum::unknown("survey"); })},
        {"reversed extent", edited([](Grid& g) { g.west = 2; })},
        {"one row", edited([](Grid& g) { g.rows = 1; })},
        {"no surfaces", edited([](Grid& g) { g.surfaces.clear(); })},
        {"unknown datum", edited([](Grid& g) { g.surfaces[0].datum = VerticalDatum::unknown("survey"); })},
        {"pivot as a surface", edited([](Grid& g) { g.surfaces[0].datum = VerticalDatum::navd88(); })},
        {"repeated datum", edited([](Grid& g) { g.surfaces[1].datum = VerticalDatum::egm2008(); })},
        {"missing node", edited([](Grid& g) { g.surfaces[0].zero.pop_back(); })},
        {"missing uncertainty", edited([](Grid& g) { g.surfaces[1].uncertainty.pop_back(); })},
        {"extra node", edited([](Grid& g) { g.surfaces[0].zero.push_back(0.5F); })},
        {"short continued flags", edited([](Grid& g) { g.surfaces[1].continued.assign(3, 0); })},
        {"implausible zero", edited([](Grid& g) { g.surfaces[0].zero[1] = 150; })},
        {"negative uncertainty", edited([](Grid& g) { g.surfaces[1].uncertainty[2] = -0.05F; })},
    };
    for (const auto& [what, grid] : invalid) {
        bool rejected = false;
        try {
            (void)datumModel({grid});
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        require(rejected, "A separation grid with " + what + " was accepted");
    }
    bool repeated = false;
    try {
        (void)datumModel({valid, valid});
    } catch (const std::invalid_argument&) {
        repeated = true;
    }
    require(repeated, "A repeated grid must be rejected");
}

// --- Normalization in the mesh ----------------------------------------------

void testConstantSeparations(const std::filesystem::path& cache) {
    const auto path = cache / "constant-regional.tif";
    writeElevationFixture(path, tile, [](double, double) { return -10.0F; });
    const std::array sources{raster(path, VerticalDatum::egm2008())};
    const auto everywhere = [](double, double) { return true; };
    for (const double separation : {2.0, -2.0}) {
        const auto model = constantModel(VerticalDatum::egm2008(), mllw(), separation);
        const auto mesh = chart::prepareReliefMesh(tile, {mllw(), &model}, sources, 40);
        expectNodes(mesh, everywhere, [&](double, double) { return -10 + separation; }, 1e-4F,
                    "A constant separation was not applied with its sign");
        const auto& record = provenance(mesh, "constant-regional");
        require(mesh.frame == "S57:12" && mesh.model == model.identity() && record.datum == "EGM2008" &&
                    record.status == chart::DatumStatus::transformed && record.used > 0 && record.omitted == 0 &&
                    near(record.uncertainty, std::hypot(0.05, 0.05), 1e-4),
                "A transformed source's provenance was incomplete");
    }
    const auto model = constantModel(VerticalDatum::egm2008(), mllw(), 2.0);
    const std::array same{raster(path, mllw())};
    const auto identity = chart::prepareReliefMesh(tile, {mllw(), &model}, same, 40);
    expectNodes(identity, everywhere, [](double, double) { return -10; }, 1e-4F,
                "A source in the frame's datum must pass through unchanged");
    require(provenance(identity, "constant-regional").status == chart::DatumStatus::identity,
            "A source in the frame's datum must be recorded as identity");

    // Land or water is judged in each source's own datum. A regional sample
    // 0.5 m below its zero is seabed in charted water, even though the frame
    // puts it 1 m above chart datum; a land DEM sample below its own zero is
    // not taken as charted land.
    const auto shallow = cache / "shallow-regional.tif";
    writeElevationFixture(shallow, tile, [](double, double) { return -0.5F; });
    const auto raise = constantModel(VerticalDatum::egm2008(), mllw(), 1.5);
    const auto all = encodePolygon(polygon(std::array{
        chart::Point{-250, -250}, chart::Point{250, -250}, chart::Point{250, 250}, chart::Point{-250, 250}}));
    const std::array water{chart::ReliefSurfaceMask{{}, all}};
    const std::array land{chart::ReliefSurfaceMask{all, {}}};
    const std::array regional{raster(shallow, VerticalDatum::egm2008())};
    const std::array dem{raster(shallow, VerticalDatum::egm2008(), Kind::landDem, true)};
    const auto wet = chart::prepareReliefMesh(tile, {mllw(), &raise}, regional, 40, {}, {}, {}, water);
    require(near(heightAt(wet, {30, 40}), 1.0, 1e-4) && near(physicalAt(wet, {30, 40}), 1.0, 1e-4),
            "Seabed raised above chart datum by its transformation was dropped from charted water");
    const auto dry = chart::prepareReliefMesh(tile, {mllw(), &raise}, dem, 40, {}, {}, {}, land);
    require(near(heightAt(dry, {30, 40}), 0.0, 1e-4),
            "A land DEM sample below its own zero was taken as charted land");
}

// A separation with a sharp 4 m peak, on a grid as fine as the mesh.
chart::VerticalDatumModel peakModel() {
    const std::array<std::string, 2> surfaces{"EGM2008", "S57:12"};
    return datumModel({separationGrid("peak", {-0.003, -0.003, 0.003, 0.003}, 61, 61, surfaces,
        [](std::size_t s, double longitude, double latitude) {
            const bool peak = std::abs(longitude) < 1e-9 && std::abs(latitude) < 1e-9;
            return s == 0 ? 0.3 + (peak ? 4.0 : 0.0) : 0.3;
        })});
}

void testVaryingSeparationBeforeFusion(const std::filesystem::path& cache) {
    const auto model = peakModel();
    const auto separation = [&](double x, double y) {
        return model.separation(VerticalDatum::egm2008(), mllw(), longitudeOf(x), latitudeOf(y)).value().meters;
    };
    const auto chartDepth = cache / "peak-enc.tif";
    const auto regional = cache / "peak-regional.tif";
    writeElevationFixture(chartDepth, tile, [](double x, double) { return x < 80 ? -8.0F : noElevation; });
    // Flat at -25 m in the chart datum: its EGM2008 values carry the opposite
    // of the separation's peak.
    writeElevationFixture(regional, tile, [&](double x, double y) {
        return static_cast<float>(-25 - separation(x, y));
    });
    const std::array sources{raster(chartDepth, mllw(), Kind::encDepth), raster(regional, VerticalDatum::egm2008())};
    const auto mesh = chart::prepareReliefMesh(tile, {mllw(), &model}, sources, 40);
    // Transformed before its shape reaches the charted depths, the regional
    // grid is flat and leaves the chart's -8 m unchanged.
    expectNodes(mesh, [](double x, double) { return x < 60; }, [](double, double) { return -8; }, 0.05F,
                "The regional shape was fused before its datum transformation");
    expectNodes(mesh, [](double x, double) { return x > 100; }, [](double, double) { return -25; }, 0.05F,
                "A spatially varying separation was not applied at each position");

    // The same raster taken as already in the chart datum does bend the
    // charted depths, so the check above is meaningful.
    const std::array untransformed{raster(chartDepth, mllw(), Kind::encDepth), raster(regional, mllw())};
    const auto bent = chart::prepareReliefMesh(tile, {mllw(), &model}, untransformed, 40);
    require(heightAt(bent, {0, 0}) < -8.2F, "The fusion fixture no longer transfers regional shape");
}

void testUnavailableDatums(const std::filesystem::path& cache) {
    const auto chartDepth = cache / "peak-enc.tif";
    const auto regional = cache / "peak-regional.tif";
    const auto model = peakModel();
    const auto elsewhere = constantModel(VerticalDatum::egm2008(), mllw(), 1, {10, 10, 11, 11});
    struct Case {
        VerticalDatum datum;
        const chart::VerticalDatumModel* model;
        const char* what;
    };
    const std::array cases{
        Case{VerticalDatum::unknown("survey"), &model, "an undocumented datum"},
        Case{VerticalDatum::egm2008(), nullptr, "a missing grid"},
        Case{VerticalDatum::egm2008(), &elsewhere, "a position outside the model"},
    };
    for (const auto& item : cases) {
        const std::array sources{raster(chartDepth, mllw(), Kind::encDepth), raster(regional, item.datum)};
        const auto mesh = chart::prepareReliefMesh(tile, {mllw(), item.model}, sources, 40);
        const auto& record = provenance(mesh, "peak-regional");
        require(record.status == chart::DatumStatus::unavailable && record.used == 0 && record.omitted > 0,
                std::string("A source with ") + item.what + " was not reported unavailable");
        require(!surfaceAt(mesh, {150, 0}), std::string("A source with ") + item.what + " was fused at datum zero");
        // Its shape must not reach the chart through curvature fusion either.
        expectNodes(mesh, [](double x, double) { return x < 60; }, [](double, double) { return -8; }, 0.05F,
                    std::string("A source with ") + item.what + " changed the charted depths");
    }

    // Partly inside the model: kept where the grid reaches, omitted elsewhere.
    const auto flat = cache / "flat-regional.tif";
    writeElevationFixture(flat, tile, [](double, double) { return -25.0F; });
    const auto east = constantModel(VerticalDatum::egm2008(), mllw(), 1, {0, -1, 1, 1});
    const std::array sources{raster(flat, VerticalDatum::egm2008())};
    const auto partial = chart::prepareReliefMesh(tile, {mllw(), &east}, sources, 40);
    const auto& record = provenance(partial, "flat-regional");
    require(record.status == chart::DatumStatus::partial && record.used > 0 && record.omitted > 0 &&
                !surfaceAt(partial, {-150, 0}) && near(heightAt(partial, {150, 0}), -24, 1e-4),
            "A source partly outside the model was not kept only where the model reaches");
    // Charted water likewise: seabed the frame cannot express is left out,
    // never drawn at the sounding datum.
    const auto water = encodePolygon(polygon(std::array{
        chart::Point{-250, -250}, chart::Point{250, -250}, chart::Point{250, 250}, chart::Point{-250, 250}}));
    const std::array masks{chart::ReliefSurfaceMask{{}, water}};
    const auto charted = chart::prepareReliefMesh(tile, {mllw(), &east}, sources, 40, {}, {}, {}, masks);
    require(!surfaceAt(charted, {-150, 0}) && near(heightAt(charted, {150, 0}), -24, 1e-4),
            "Charted seabed without a datum transformation was drawn at the sounding datum");
    // A sounding in that hole is left out with it and counted, although it
    // is in the frame's datum; one over seabed that stays is kept.
    const std::array observations{chart::ReliefObservationSource{mllw(), "US5HOLE 1.0"}};
    const std::array controls{
        chart::ReliefControl{{-150.25, 10.5}, -20.0F, chart::ReliefControlKind::depth, 0},
        chart::ReliefControl{{150.25, 10.5}, -20.0F, chart::ReliefControlKind::depth, 0},
    };
    const auto sounded =
        chart::prepareReliefMesh(tile, {mllw(), &east, observations}, sources, 40, {}, controls, {}, masks);
    const auto& soundings = provenance(sounded, "US5HOLE 1.0");
    require(!vertexAt(sounded, controls[0].position) && near(heightAt(sounded, controls[1].position), -20, 0.005) &&
                soundings.status == chart::DatumStatus::partial && soundings.used == 1 && soundings.omitted == 1,
            "A sounding in withheld seabed was dropped without being counted");

    chart::ReliefDatumSummary summary{{"MLLW"}, 1, 0, {"peak-regional"}};
    require(summary.text() == "Relief datum MLLW | some elevations lack a datum conversion (1 tile)" &&
                chart::ReliefDatumSummary{{"MLLW"}, 0, 0, {}}.text() == "Relief datum MLLW",
            "The degraded datum status was not concise: " + summary.text());
}

void testObservationDatums(const std::filesystem::path& cache) {
    const auto chartDepth = cache / "flat-enc.tif";
    writeElevationFixture(chartDepth, tile, [](double, double) { return -8.0F; });
    // LAT lies 0.3 m below MLLW here: z_MLLW = z_LAT - 0.3.
    const auto model = constantModel(lowestAstronomicalTide(), mllw(), -0.3);
    const std::array observations{
        chart::ReliefObservationSource{mllw(), "US5TEST1 1.0"},
        chart::ReliefObservationSource{lowestAstronomicalTide(), "US5TEST2 3.0"},
        chart::ReliefObservationSource{VerticalDatum::unknown("US5TEST3"), "US5TEST3 1.0"},
    };
    using Control = chart::ReliefControl;
    using chart::ReliefControlKind::depth, chart::ReliefControlKind::depthLimit;
    const std::array controls{
        Control{{-105.25, -55.75}, -3.25F, depth, 0},   // Sounding.
        Control{{48.125, -149.625}, 0.75F, depth, 0},   // Drying height.
        Control{{-85.25, -110.5}, -1.75F, depthLimit, 0}, // Least depth over the -8 m seabed.
        Control{{132.25, -108.75}, -5.0F, depth, 1},
        Control{{20.25, 60.5}, -2.0F, depthLimit, 1},
        Control{{-40.75, 120.25}, -1.0F, depth, 2},    // Undocumented datum.
        Control{{60.5, 30.25}, 9.0F, depth, 7},         // No such source.
    };
    const std::array sources{raster(chartDepth, mllw(), Kind::encDepth)};
    const auto mesh = chart::prepareReliefMesh(tile, {mllw(), &model, observations}, sources, 40, {}, controls);
    const std::array<std::pair<chart::Point, float>, 5> kept{{
        {controls[0].position, -3.25F}, {controls[1].position, 0.75F}, {controls[2].position, -1.75F},
        {controls[3].position, -5.3F}, {controls[4].position, -2.3F},
    }};
    for (const auto& [position, elevation] : kept) {
        require(near(heightAt(mesh, position), elevation, 0.005) && near(physicalAt(mesh, position), elevation, 0.005),
                "A charted observation lost its position or its value in the frame at (" +
                    std::to_string(position.x) + ", " + std::to_string(position.y) + ")");
    }
    require(!vertexAt(mesh, controls[5].position) && !vertexAt(mesh, controls[6].position),
            "An observation without a usable datum was inserted into the mesh");
    const auto& first = provenance(mesh, "US5TEST1 1.0");
    const auto& second = provenance(mesh, "US5TEST2 3.0");
    const auto& third = provenance(mesh, "US5TEST3 1.0");
    const auto& orphans = provenance(mesh, "observations without a datum");
    require(first.status == chart::DatumStatus::identity && first.used == 3 &&
                second.status == chart::DatumStatus::transformed && second.used == 2 && second.datum == "S57:23" &&
                third.status == chart::DatumStatus::unavailable && third.omitted == 1 && orphans.omitted == 1,
            "Observation provenance did not record each source's datum and status");
}

// Separations that vary across a tile edge leave both tiles in agreement.
void testSharedEdges(const std::filesystem::path& cache) {
    const std::array<std::string, 2> surfaces{"EGM2008", "S57:12"};
    const auto model = datumModel({separationGrid("slope", {-0.01, -0.01, 0.01, 0.01}, 5, 5, surfaces,
        [](std::size_t s, double longitude, double latitude) {
            return s == 0 ? 0.3 + 100 * longitude + 50 * latitude : 0.25;
        })});
    const auto path = cache / "edge-regional.tif";
    writeElevationFixture(path, tile, [](double x, double y) {
        return static_cast<float>(-20 + 3 * std::sin(x / 50) + 2 * std::cos(y / 70));
    });
    const std::array sources{raster(path, VerticalDatum::egm2008())};
    const chart::Bounds westTile{-200, -100, 0, 100}, eastTile{0, -100, 200, 100};
    const auto west = chart::prepareReliefMesh(westTile, {mllw(), &model}, sources, 20);
    const auto east = chart::prepareReliefMesh(eastTile, {mllw(), &model}, sources, 20);
    for (double y = -100; y <= 100; y += 10) {
        const auto a = vertexAt(west, {0, y}), b = vertexAt(east, {0, y});
        require(a && b, "A shared tile edge lost a vertex");
        const auto& p = west.vertices[*a];
        const auto& q = east.vertices[*b];
        require(near(p.elevation, q.elevation, 1e-3) && near(west.physical[*a], east.physical[*b], 1e-3) &&
                    near(p.nx, q.nx, 1e-4) && near(p.ny, q.ny, 1e-4) && near(p.nz, q.nz, 1e-4),
                "Adjacent tiles disagree at a shared edge after a varying datum transformation");
    }
    const auto expected = -20 + 3 * std::sin(0.0) + 2 * std::cos(0.0) + 0.05;
    require(near(heightAt(east, {0, 0}), expected, 1e-3), "The edge was not in the chart datum");
}

void testOrderIndependence(const std::filesystem::path& cache) {
    const auto chartDepth = cache / "order-enc.tif";
    const auto dem = cache / "order-dem.tif";
    const auto regional = cache / "order-regional.tif";
    writeElevationFixture(chartDepth, tile, [](double x, double) { return x < 0 ? -6.0F : noElevation; });
    writeElevationFixture(dem, tile, [](double x, double) { return x > 50 ? 5.0F : noElevation; });
    writeElevationFixture(regional, tile, [](double x, double y) {
        return static_cast<float>(x / 20 + y / 40 - 3);
    });
    const std::array<std::string, 2> surfaces{"EGM2008", "S57:12"};
    const std::array observations{chart::ReliefObservationSource{mllw(), "A"},
                                  chart::ReliefObservationSource{lowestAstronomicalTide(), "B"}};
    const std::array reversed{observations[1], observations[0]};
    // EGM2008, NAVD 88 (the pivot), MLLW and LAT in one model of two grids.
    const auto combined = datumModel({separationGrid("order", {-1, -1, 1, 1}, 3, 3, surfaces,
        [](std::size_t s, double, double) { return s == 0 ? 0.4 : -0.6; }),
        separationGrid("tide", {-1, -1, 1, 1}, 3, 3,
                       std::array<std::string, 2>{"S57:23", "S57:12"},
                       [](std::size_t s, double, double) { return s == 0 ? -0.9 : -0.6; })});
    using Control = chart::ReliefControl;
    std::vector<Control> controls{{{-105.25, -55.75}, -3.25F, chart::ReliefControlKind::depth, 0},
                                  {{132.25, -108.75}, -5.0F, chart::ReliefControlKind::depth, 1},
                                  {{-85.25, 110.5}, -1.75F, chart::ReliefControlKind::depthLimit, 1}};
    auto remapped = controls;
    for (auto& control : remapped) control.datum = static_cast<std::uint16_t>(1 - control.datum);

    const std::array forward{raster(chartDepth, mllw(), Kind::encDepth),
                             raster(dem, VerticalDatum::navd88(), Kind::landDem, true),
                             raster(regional, VerticalDatum::egm2008())};
    const std::array backward{forward[2], forward[1], forward[0]};
    const auto a = chart::prepareReliefMesh(tile, {mllw(), &combined, observations}, forward, 40, {}, controls);
    const auto b = chart::prepareReliefMesh(tile, {mllw(), &combined, reversed}, backward, 40, {}, remapped);
    const auto vertex = [](const chart::ReliefVertex& v) { return std::tuple{v.x, v.y, v.elevation, v.material}; };
    const auto physical = [](float x, float y) { return x == y || (std::isnan(x) && std::isnan(y)); };
    auto sorted = [](std::vector<chart::ReliefProvenance> records) {
        std::ranges::sort(records, {}, &chart::ReliefProvenance::source);
        return records;
    };
    require(a.indices == b.indices && std::ranges::equal(a.vertices, b.vertices, {}, vertex, vertex) &&
                std::ranges::equal(a.physical, b.physical, physical) &&
                sorted(a.provenance) == sorted(b.provenance),
            "The mesh depended on the order of its sources or observation datums");
    require(near(heightAt(a, controls[1].position), -5.3, 0.005) &&
                near(heightAt(a, {150, 0}), 5.6, 0.005) && near(heightAt(a, {-150, -150}), -6, 0.005),
            "The order fixture is out of date");

    // Each tile's frame comes from its most detailed charted cell.
    const auto cell = [](VerticalDatum datum) {
        auto data = std::make_shared<chart::EncReliefData>();
        data->datums.soundings = {std::move(datum)};
        return std::shared_ptr<const chart::EncReliefData>(std::move(data));
    };
    const auto undocumented = cell(VerticalDatum::unknown("US5FINE"));
    const auto harbour = cell(mllw());
    const auto approach = cell(lowestAstronomicalTide());
    using Layer = chart::ReliefMeshInputs::Layer;
    const std::array<Layer, 3> layers{{{{5, 20000}, undocumented}, {{4, 40000}, harbour}, {{3, 80000}, approach}}};
    require(chart::reliefFrame(layers) == mllw() && chart::reliefFrame(std::span(layers).last(1)) ==
                lowestAstronomicalTide() && chart::reliefFrame(std::span(layers).first(1)) ==
                VerticalDatum::unknown("US5FINE") && chart::reliefFrame({}) == VerticalDatum::egm2008(),
            "A tile's datum frame must come from its most detailed documented chart");
}

// Only a catalogue answer is recorded as a 3DEP raster's datum. A service
// error or an empty catalogue names none and must be asked again later.
void testUsgsCatalogue() {
    const auto navd = chart::usgsCatalogueDatum(
        R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}},{"attributes":{"VerticalDatum":"NAVD88"}}]})");
    const auto mixed = chart::usgsCatalogueDatum(
        R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}},{"attributes":{"VerticalDatum":"NGVD 29"}}]})");
    require(navd == VerticalDatum::navd88() && mixed && !mixed->known() && mixed->id.find("NGVD 29") != std::string::npos,
            "A 3DEP catalogue answer did not give the datums of its DEMs");
    require(!chart::usgsCatalogueDatum(R"({"error":{"code":500,"message":"Error performing query operation"}})") &&
                !chart::usgsCatalogueDatum(R"({"features":[]})") && !chart::usgsCatalogueDatum(""),
            "A 3DEP service error or empty catalogue would be recorded as a datum");
}

void testCacheIdentity() {
    const auto first = std::make_shared<const chart::VerticalDatumModel>(
        constantModel(VerticalDatum::egm2008(), mllw(), 1));
    const auto second = std::make_shared<const chart::VerticalDatumModel>(
        constantModel(VerticalDatum::egm2008(), mllw(), 1.01));
    chart::ReliefMeshInputs base{mllw(), first, {raster("relief-v1/etopo/10/309/378.nc", VerticalDatum::egm2008())},
                                 {}};
    const chart::ReliefTile id{10, 309, 378};
    const auto key = base.cacheKey(id, 64);
    require(key && base.cacheKey(id, 64) == key, "Equal inputs must name the same stored mesh");
    auto variant = [&](auto change) {
        auto copy = base;
        change(copy);
        return copy;
    };
    auto chartLayer = std::make_shared<chart::EncReliefData>();
    chartLayer->cacheKey = "offshore-enc";
    const auto charted = variant([&](auto& input) { input.enc.push_back({{1, 3500000}, chartLayer}); });
    const auto chartedKey = charted.cacheKey(id, 64);
    require(key->find("|offshore-lod-") != std::string::npos &&
                chartedKey && chartedKey->find("|offshore-lod-") == std::string::npos,
            "Only uncharted single-raster tiles should migrate to the offshore mesh cache key");
    const std::vector<chart::ReliefMeshInputs> changed{
        variant([&](auto& input) { input.model = second; }),
        variant([&](auto& input) { input.frame = lowestAstronomicalTide(); }),
        variant([&](auto& input) { input.rasters[0].identity = "replaced"; }),
        variant([&](auto& input) { input.rasters[0].datum = VerticalDatum::unknown("etopo"); }),
        variant([&](auto& input) { input.rasters[0].kind = Kind::landDem; }),
    };
    for (const auto& input : changed) {
        require(!(input == base) && input.cacheKey(id, 64) != key,
                "A changed datum, model or source must build a new mesh");
    }
    require(!changed[0].sameFrame(base) && !changed[1].sameFrame(base) && changed[2].sameFrame(base),
            "Only a frame or model change may withdraw a visible mesh");
    require(base.cacheKey({10, 310, 378}, 64) != key && base.cacheKey(id, 32) != key,
            "The tile and resolution must name a stored mesh");
    require(!variant([](auto& input) { input.rasters[0].identity.clear(); }).cacheKey(id, 64),
            "A source without a stable identity must not be cached");
}

void testCommonPhysicalFrame(const std::filesystem::path& cache) {
    using chart::DatumArea;
    constexpr DatumArea westArea{-1, -1, 0, 1}, eastArea{0, -1, 1, 1};
    const std::array depths{mllw(), lowestAstronomicalTide()};
    const std::array<std::string, 3> surfaces{"EGM2008", "S57:12", "S57:23"};
    const auto model = datumModel({separationGrid("common", {-2, -2, 2, 2}, 3, 3, surfaces,
        [](std::size_t source, double, double) { return std::array{0.0, -1.25, -0.25}[source]; })});
    const auto westFrame = model.commonFrame(std::span(depths).first(1), westArea);
    const auto eastFrame = model.commonFrame(std::span(depths).last(1), eastArea);
    require(westFrame && westFrame == eastFrame && eastFrame == VerticalDatum::egm2008(),
            "Adjacent chart datums did not choose a common physical frame when valid transformations exist");
    const auto outside = model.commonFrame(depths, {3, -1, 4, 1});
    require(!outside, "A datum transformation was extrapolated");
    require(!model.commonFrame(std::array{mllw(), VerticalDatum::unknown("unverified")}, westArea),
            "An unknown datum was treated as a candidate for a physical transform");

    constexpr chart::Bounds westTile{-400, -200, 0, 200}, eastTile{0, -200, 400, 200};
    const auto pathA = cache / "common-west.tif";
    const auto pathB = cache / "common-east.tif";
    writeElevationFixture(pathA, westTile, [](double, double) { return -2.0F; });
    writeElevationFixture(pathB, eastTile, [](double, double) { return -3.0F; });
    const std::array westRasters{raster(pathA, mllw(), Kind::encDepth)};
    const std::array eastRasters{raster(pathB, lowestAstronomicalTide(), Kind::encDepth)};
    const std::array input{
        std::make_shared<const chart::ReliefMesh>(chart::prepareReliefMesh(westTile, {*westFrame, &model}, westRasters, 20)),
        std::make_shared<const chart::ReliefMesh>(chart::prepareReliefMesh(eastTile, {*eastFrame, &model}, eastRasters, 40))};
    const auto stitched = chart::stitchReliefMeshes(input);
    require(stitched.tiles.size() == 2 && stitched.issues.empty(), "Transformable mixed-datum tiles did not stitch");
    for (const auto& tile : stitched.tiles) {
        require(near(physicalAt(*tile.mesh, {0, 0}), -3.25, 1e-5) &&
                near(heightAt(*tile.mesh, {0, 0}), -3.25, 1e-5) &&
                tile.mesh->provenance.front().status == chart::DatumStatus::transformed,
                "The mixed-datum seam lost the signed transformation or its provenance");
    }
}

void testWarpedRasterFootprints(const std::filesystem::path& cache) {
    // The padded raster has samples outside its two-metre geometry, much
    // narrower than this mesh's twenty-metre sampling interval.
    const auto narrowRaster = cache / "narrow-chart.tif";
    const auto defaultRaster = cache / "default-chart.tif";
    const auto footprint = cache / "narrow-chart.wkb";
    writeElevationFixture(narrowRaster, tile, [](double, double) { return -5.0F; });
    writeElevationFixture(defaultRaster, tile, [](double, double) { return -9.0F; });
    auto strip = polygon(std::array{chart::Point{-1, -200}, chart::Point{1, -200},
                                    chart::Point{1, 200}, chart::Point{-1, 200}});
    auto hole = polygon(std::array{chart::Point{-0.5, 18}, chart::Point{0.5, 18},
                                         chart::Point{0.5, 22}, chart::Point{-0.5, 22}});
    require(strip.addRing(hole.getExteriorRing()) == OGRERR_NONE, "Cannot encode narrow chart support hole");
    const auto wkb = encodePolygon(strip);
    {
        std::ofstream output(footprint, std::ios::binary);
        output.write(reinterpret_cast<const char*>(wkb.data()), static_cast<std::streamsize>(wkb.size()));
        require(static_cast<bool>(output), "Cannot save narrow chart support fixture");
    }
    const auto model = constantModel(lowestAstronomicalTide(), mllw(), 2.0);
    auto narrow = raster(narrowRaster, lowestAstronomicalTide(), Kind::encDepth);
    narrow.footprint = footprint;
    const std::array sources{narrow, raster(defaultRaster, mllw(), Kind::encDepth)};
    const auto mesh = chart::prepareReliefMesh(tile, {mllw(), &model}, sources, 20);
    require(near(physicalAt(mesh, {0, 0}), -3, 0.001) && near(physicalAt(mesh, {0, -20}), -3, 0.001),
            "A narrow raster did not supply its exact, transformed ENC values");
    require(near(physicalAt(mesh, {0, 20}), -9, 0.001) && near(physicalAt(mesh, {-20, 0}), -9, 0.001) &&
            near(physicalAt(mesh, {20, 0}), -9, 0.001) &&
            mesh.provenance.front().status == chart::DatumStatus::transformed,
            "A warped raster leaked across its datum polygon or its hole");
}

// --- On-demand VDatum -----------------------------------------------------------

// A stand-in for NOAA VDatum. MLLW's zero rises northward and eastward and is
// undefined (-999999) on "land" west of 74.5° W; EGM2008's rises eastward.
// Every region but the contiguous one refuses every point, so Chesapeake/
// Delaware nodes fall back to the contiguous region.
struct FakeVdatum {
    std::vector<std::string> urls;
    std::mutex mutex;
    std::atomic<bool> unreachable{};
    // Points east of this longitude fail as if VDatum could not be reached.
    std::atomic<double> unreachableEastOf{std::numeric_limits<double>::infinity()};
    std::chrono::milliseconds delay{};
    std::atomic<int> inFlight{};
    std::atomic<int> peak{};

    static double mllwZero(double longitude, double latitude) {
        return -0.8 + 0.5 * (latitude - 40.5) + 0.3 * (longitude + 74.5);
    }
    static double egm2008Zero(double longitude) { return -32.0 + 0.2 * (longitude + 74.0); }

    static std::string answer(double zero, const char* uncertainty) {
        return R"({"region":"CONTIGUOUS","t_z":")" + std::to_string(zero) + R"(","uncertainty":")" + uncertainty +
               R"("})";
    }

    std::string operator()(const std::string& url) {
        {
            const std::lock_guard lock(mutex);
            urls.push_back(url);
        }
        const int now = ++inFlight;
        for (int seen = peak; now > seen && !peak.compare_exchange_weak(seen, now);) {}
        std::this_thread::sleep_for(delay);
        --inFlight;
        if (unreachable) throw std::runtime_error("VDatum is unreachable");
        const auto value = [&](const std::string& name) {
            auto start = url.find('?' + name + '=');
            if (start == std::string::npos) start = url.find('&' + name + '=');
            require(start != std::string::npos, "A VDatum request lacks " + name);
            const auto from = start + name.size() + 2;
            return url.substr(from, url.find('&', from) - from);
        };
        if (value("region") != "contiguous") return R"({"errorCode":412,"message":"Uncaught error"})";
        require(url.starts_with("https://vdatum.noaa.gov/vdatumweb/api/convert?") && value("region") == "contiguous" &&
                    value("t_v_frame") == "NAVD88" && value("t_h_frame") == "NAD83_2011" && value("s_z") == "0",
                "A VDatum request named the wrong region or target: " + url);
        const double longitude = std::stod(value("s_x")), latitude = std::stod(value("s_y"));
        if (longitude > unreachableEastOf) throw std::runtime_error("VDatum is unreachable here");
        if (value("s_v_frame") == "EGM2008") {
            require(value("s_h_frame") == "WGS84_G1674" && value("s_v_geoid") == "egm2008",
                    "An EGM2008 request named the wrong frame: " + url);
            return answer(egm2008Zero(longitude), "NaN");
        }
        require(value("s_v_frame") == "MLLW" && value("s_h_frame") == "NAD83_2011",
                "A tidal request named the wrong frame: " + url);
        return longitude < -74.5 ? answer(-999999, "") : answer(mllwZero(longitude, latitude), "0.07");
    }

    chart::VdatumTransport transport() {
        return [this](const std::string& url, std::stop_token) { return (*this)(url); };
    }

    std::size_t count(std::string_view part) const {
        return static_cast<std::size_t>(
            std::ranges::count_if(urls, [&](const std::string& url) { return url.find(part) != std::string::npos; }));
    }
};

std::filesystem::path writeLocalDatumGridFixture(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    require(driver, "GeoTIFF driver is required for local datum grids");
    const auto rasterPath = directory / "zeros.tif";
    {
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
            driver->Create(rasterPath.c_str(), 3, 3, 1, GDT_Float32, nullptr), GDALClose);
        OGRSpatialReference reference;
        double transform[]{-74.5, 0.1, 0, 40.8, 0, -0.1};
        require(dataset && reference.importFromEPSG(4326) == OGRERR_NONE &&
                dataset->SetSpatialRef(&reference) == CE_None && dataset->SetGeoTransform(transform) == CE_None,
                "Could not georeference the local zero surface");
        std::array<float, 9> zeros;
        zeros.fill(-1.25);
        require(dataset->GetRasterBand(1)->RasterIO(GF_Write, 0, 0, 3, 3, zeros.data(), 3, 3,
                                                    GDT_Float32, 0, 0) == CE_None,
                "Could not write the local zero surface");
    }
    const auto manifest = directory / "grids.json";
    {
        std::ofstream output(manifest);
        output << R"({"grids":[{"name":"fixture","provider":"test","version":"1","epoch":"2020.0",
            "pivot":"NAVD88","units":"m","positive":"up","surfaces":[
            {"datum":"S57:12","file":"zeros.tif","uncertainty_m":0.12}]}]})";
        require(static_cast<bool>(output), "Could not write the local datum grid manifest");
    }
    return manifest;
}

void testLocalDatumGrids(const std::filesystem::path& directory) {
    const auto manifest = writeLocalDatumGridFixture(directory);
    auto resources = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{64 * 1024, 16 * 1024});
    auto model = chart::loadLocalDatumGrids(manifest, resources);
    const auto shift = model->separation(VerticalDatum::navd88(), mllw(), -74.35, 40.65);
    require(shift && near(shift->meters, 1.25, 1e-6) && near(shift->uncertainty, 0.12, 1e-6),
            "Local zero grids must preserve the direction and uncertainty of the transformation");
    require(!model->separation(VerticalDatum::navd88(), mllw(), -74.1, 40.65) &&
            !model->separation(VerticalDatum::navd88(), lowestAstronomicalTide(), -74.35, 40.65),
            "Local grids must report missing regions and unsupported datums");
    const auto loaded = resources->snapshot();
    const auto datum = static_cast<std::size_t>(chart::ResourceKind::datum);
    require(loaded.bytes[datum] >= 9 * (2 * sizeof(float) + 1) && loaded.bytes[datum] == loaded.peakBytes[datum] &&
            loaded.temporaryBytes == 0 && loaded.peakTemporaryBytes > 0,
            "Local grids must keep one retained charge and release their decode workspace");
    model.reset();
    require(resources->snapshot().cpuBytes == 0, "Destroying a datum model must release its sample charge");

    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
        const auto rasterPath = directory / "zeros.tif";
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
            driver->Create(rasterPath.c_str(), 128, 128, 1, GDT_Float32, nullptr), GDALClose);
        OGRSpatialReference reference;
        double transform[]{-74.5, 0.001, 0, 40.8, 0, -0.001};
        require(dataset && reference.importFromEPSG(4326) == OGRERR_NONE &&
                dataset->SetSpatialRef(&reference) == CE_None && dataset->SetGeoTransform(transform) == CE_None,
                "Could not georeference the oversized zero surface");
    }
    auto limited = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{64 * 1024, 16 * 1024});
    bool rejectedBeforeDecode = false;
    try {
        (void)chart::loadLocalDatumGrids(manifest, limited);
    } catch (const chart::ResourcePressure&) {
        const auto budget = limited->snapshot();
        rejectedBeforeDecode = budget.peakTemporaryBytes == 0 && budget.cpuBytes == 0;
    }
    require(rejectedBeforeDecode, "Grid dimensions must reject an oversized sample allocation before decoding");
}

void testVdatumFetchLifetime(const std::filesystem::path& directory) {
    const auto lattice = chart::vdatumLattice(13, -72.75, 41.25, -72.70, 41.30, false);
    const auto epoch = std::chrono::system_clock::time_point(std::chrono::seconds(1'700'000'000));
    std::atomic<int> sent{};
    chart::VdatumCachePolicy policy;
    policy.positiveLifetime = std::chrono::seconds(1);
    policy.now = [&] { return epoch + std::chrono::seconds(2 * sent.load()); };
    chart::VdatumSeparations separation(directory, 1, [&](const std::string&, std::stop_token) {
        require(++sent <= 16, "A single lattice fetch repeatedly requested its own expired nodes");
        return std::string(R"({"t_z":"1.2","uncertainty":"0.03"})");
    }, policy);
    const auto model = separation.fetch(lattice, {});
    const auto shift = model.separation(VerticalDatum::egm2008(), VerticalDatum::navd88(), -72.73, 41.27);
    require(shift && near(shift->meters, 1.2, 1e-6),
            "All samples admitted to one lattice fetch must survive slow requests");
    require(sent == 4, "A slow fetch must not re-request its samples (sent " + std::to_string(sent.load()) + ")");
    require(!separation.stored(lattice), "Expired samples must be checked again on the next fetch");
}

void testConcurrentVdatum(const std::filesystem::path& directory) {
    FakeVdatum fake;
    const auto shared = chart::vdatumLattice(13, -74.125, 40.5, -74.0625, 40.5625, true);
    chart::VdatumSeparations first(directory, 3, fake.transport());
    chart::VdatumSeparations second(directory, 3, fake.transport());
    std::barrier start(3);
    auto work = [&](chart::VdatumSeparations& cache) {
        start.arrive_and_wait();
        return cache.fetch(shared, {});
    };
    auto a = std::async(std::launch::async, work, std::ref(first));
    auto b = std::async(std::launch::async, work, std::ref(second));
    start.arrive_and_wait();
    const auto model = a.get();
    require(model.identity() == b.get().identity() && !fake.urls.empty() &&
            fake.urls.size() == std::set(fake.urls.begin(), fake.urls.end()).size(),
            "Concurrent jobs must publish and reuse only one answer per node");
    FakeVdatum unused;
    chart::VdatumSeparations offline(directory, 2, unused.transport());
    const auto coarser = chart::vdatumLattice(12, -74.125, 40.5, -74.0625, 40.5625, true);
    const auto warmed = offline.stored(coarser);
    require(warmed && warmed->separation(VerticalDatum::egm2008(), mllw(), -74.09, 40.53) &&
                unused.urls.empty(),
            "Aligned transformation samples must reopen offline at a different zoom");
}

void testVdatumLattice() {
    const auto harbour = chart::vdatumLattice(14, -74.02, 40.55, -73.98, 40.62, true);
    require(harbour.step == 1 && harbour.west == -2369 && harbour.east == -2367 && harbour.south == 1297 &&
                harbour.north == 1300 && harbour.tidal,
            "A harbour tile's VDatum lattice does not enclose it at 1/32 degree");
    for (const auto& [zoom, step, geodetic] :
         {std::tuple{15, 1, 16}, std::tuple{13, 1, 16}, std::tuple{12, 2, 16}, std::tuple{9, 16, 16},
          std::tuple{8, 32, 32}, std::tuple{5, 256, 256}, std::tuple{3, 256, 256}, std::tuple{1, 256, 256}}) {
        const auto lattice = chart::vdatumLattice(zoom, -74.0, 40.0, -73.9, 40.1, false);
        require(lattice.step == step && lattice.geodetic == geodetic, "The VDatum node spacing does not follow the zoom");
    }
    // A tile asks for a few nodes at any zoom, however wide it is. Below
    // zoom 5, its lattice covers only VDatum's regions, at most 8 x 5 steps.
    for (int zoom = 1; zoom <= 18; ++zoom) {
        const double width = 360.0 / (1 << zoom);
        const auto lattice = chart::vdatumLattice(zoom, -74.0, 20.0, -74.0 + width, 20.0 + width, true);
        const int across = (lattice.east - lattice.west) / lattice.step;
        const int down = (lattice.north - lattice.south) / lattice.step;
        require(zoom >= 5 ? across <= 3 && down <= 3 : across <= 8 && down <= 5,
                "A zoomed-out tile asks VDatum for too many nodes at zoom " + std::to_string(zoom));
    }
    const auto hemisphere = chart::vdatumLattice(1, -180, 0, 0, 85, true);
    require(hemisphere.west == -128 * 32 && hemisphere.east == -64 * 32 && hemisphere.south == 16 * 32 &&
                hemisphere.north == 56 * 32,
            "A zoom-1 lattice does not cover just VDatum's regions");
    const auto point = chart::vdatumLattice(11, -74.0, 40.5, -74.0, 40.5, false);
    require(point.east == point.west + point.step && point.north == point.south + point.step,
            "A lattice needs two nodes along each axis");
    require(chart::VdatumSeparations::covers(harbour) &&
                !chart::VdatumSeparations::covers(chart::vdatumLattice(10, -10, 40, -9, 41, true)) &&
                !chart::VdatumSeparations::covers(chart::vdatumLattice(10, -158.2, 21.2, -157.6, 21.6, true)),
            "VDatum coverage must follow the regions its API serves");
}

void testVdatumAnswers(const std::filesystem::path& directory) {
    FakeVdatum vdatum;
    vdatum.delay = std::chrono::milliseconds(2);
    constexpr unsigned requests = 3;
    chart::VdatumSeparations separations(directory, requests, vdatum.transport());
    // 1/16 degree over the lower Hudson: 7 x 6 MLLW nodes, the western two
    // columns on "land". Those take MLLW from the rings around them: one ring
    // for the column next to water, two for the other, 74 MLLW nodes in all,
    // 46 of them inside the Chesapeake/Delaware box. EGM2008 on 3 x 3 nodes,
    // all within half a degree of that box, so asked there first.
    const auto lattice = chart::vdatumLattice(12, -74.62, 40.40, -74.30, 40.65, true);
    const auto requestsBefore = chart::relief_profile::snapshot().counters[static_cast<std::size_t>(
        chart::relief_profile::Counter::vdatumRequests)];
    const auto model = separations.fetch(lattice, {});
    require(chart::relief_profile::snapshot().counters[static_cast<std::size_t>(
                chart::relief_profile::Counter::vdatumRequests)] - requestsBefore == vdatum.urls.size(),
            "The relief profile did not count VDatum requests");
    require(vdatum.count("region=contiguous") == 74 + 9 && vdatum.count("region=chesapeak_delaware") == 46 + 9 &&
                vdatum.count("s_v_frame=MLLW") == 74 + 46 &&
                vdatum.urls.size() == std::set(vdatum.urls.begin(), vdatum.urls.end()).size(),
            "VDatum was not asked once per node, in the region that answers: " + std::to_string(vdatum.urls.size()));
    require(vdatum.peak > 1 && vdatum.peak <= static_cast<int>(requests),
            "VDatum queries were not kept in flight up to the limit: " + std::to_string(vdatum.peak));
    for (const auto& [longitude, latitude] : {std::pair{-74.3125, 40.5}, std::pair{-74.33, 40.61}}) {
        const auto separation = model.separation(VerticalDatum::egm2008(), mllw(), longitude, latitude);
        require(separation && !separation->continued &&
                    near(separation->meters,
                         FakeVdatum::egm2008Zero(longitude) - FakeVdatum::mllwZero(longitude, latitude), 2e-4),
                "A VDatum separation was not interpolated from the answered zeros");
    }
    const auto navd = model.separation(VerticalDatum::navd88(), mllw(), -74.3125, 40.5);
    require(navd && near(navd->meters, -FakeVdatum::mllwZero(-74.3125, 40.5), 1e-4) &&
                near(navd->uncertainty, 0.07, 1e-4),
            "NAVD 88, VDatum's pivot here, was not related to MLLW");
    const auto land = model.separation(VerticalDatum::navd88(), mllw(), -74.62, 40.5);
    require(land && land->continued, "MLLW was not carried over nodes VDatum leaves undefined on land");

    const auto asked = vdatum.urls.size();
    require(separations.fetch(lattice, {}).identity() == model.identity() && vdatum.urls.size() == asked,
            "A node VDatum has answered was asked again");
    FakeVdatum unused;
    chart::VdatumSeparations reopened(directory, requests, unused.transport());
    const auto stored = reopened.stored(lattice);
    require(stored && stored->identity() == model.identity() && unused.urls.empty(),
            "Recorded VDatum answers were not reused by a new session");
    require(!reopened.stored(chart::vdatumLattice(12, -74.0, 40.7, -73.8, 40.9, true)),
            "A lattice with unasked nodes was taken as complete");
    const auto geodetic = reopened.stored(chart::vdatumLattice(12, -74.62, 40.40, -74.30, 40.65, false));
    require(geodetic && geodetic->separation(VerticalDatum::navd88(), VerticalDatum::egm2008(), -74.4, 40.5) &&
                !geodetic->separation(mllw(), VerticalDatum::egm2008(), -74.4, 40.5),
            "A tile without charts must relate only NAVD 88 and EGM2008");

    // Land takes MLLW from the nearest ring of water nodes, up to six
    // lattice steps away; land farther inland stays without MLLW.
    const auto inland = reopened.fetch(chart::vdatumLattice(14, -74.60, 40.49, -74.57, 40.51, true), {});
    const auto carried = inland.separation(VerticalDatum::navd88(), mllw(), -74.58, 40.5);
    require(carried && carried->continued && near(carried->meters, -FakeVdatum::mllwZero(-74.5, 40.5), 0.05),
            "A lattice without water did not take MLLW from the nearest water");
    // Nodes five and six steps from the water at 74.5° W still carry it.
    const auto reach = reopened.fetch(chart::vdatumLattice(14, -74.69, 40.49, -74.66, 40.51, true), {})
                           .separation(VerticalDatum::navd88(), mllw(), -74.67, 40.5);
    require(reach && reach->continued && near(reach->meters, -FakeVdatum::mllwZero(-74.5, 40.5), 0.05),
            "MLLW was not carried six lattice steps inland");
    require(!reopened.fetch(chart::vdatumLattice(14, -74.95, 40.49, -74.92, 40.51, true), {})
                 .separation(VerticalDatum::navd88(), mllw(), -74.93, 40.5),
            "MLLW was carried farther inland than six lattice steps");
    // A land position that two lattices share takes the same MLLW from both,
    // so neighbouring tiles meet without a step.
    const auto eastward = reopened.fetch(chart::vdatumLattice(14, -74.57, 40.49, -74.45, 40.51, true), {});
    for (const double latitude : {40.47, 40.49, 40.5, 40.51}) {
        const auto west = inland.separation(VerticalDatum::navd88(), mllw(), -74.565, latitude);
        const auto east = eastward.separation(VerticalDatum::navd88(), mllw(), -74.565, latitude);
        require(west && east && near(west->meters, east->meters, 1e-6),
                "Two tiles carried MLLW to a shared land position differently");
    }
    unused.urls.clear();

    // Coarse online samples cannot justify interpolation across an entire
    // VDatum region. Keep ENC relief and avoid issuing speculative calls.
    FakeVdatum wide;
    chart::VdatumSeparations hemispheric(directory / "hemisphere", requests, wide.transport());
    const auto coarse = hemispheric.fetch(chart::vdatumLattice(1, -180, 0, 0, 85, true), {});
    require(!coarse.separation(VerticalDatum::egm2008(), mllw(), -72, 40) && wide.urls.empty(),
            "A zoom-1 tile should omit incompatible elevation without authoritative regional grids");

    // EGM2008 corners just north of the contiguous box are still asked for.
    const auto north = reopened.fetch(chart::vdatumLattice(14, -68.05, 47.85, -68.0, 47.88, false), {});
    require(north.separation(VerticalDatum::navd88(), VerticalDatum::egm2008(), -68.02, 47.87) &&
                unused.count("s_y=48.00000") > 0,
            "EGM2008 nodes just outside a VDatum region's box were not asked for");
    unused.urls.clear();

    const auto outside = chart::vdatumLattice(10, -10, 40, -9, 41, true);
    require(!reopened.fetch(outside, {}).separation(VerticalDatum::egm2008(), mllw(), -9.5, 40.5) &&
                unused.urls.empty(),
            "VDatum was asked about a place outside its regions");

    FakeVdatum down;
    down.unreachable = true;
    chart::VdatumSeparations failing(directory / "failing", requests, down.transport());
    bool threw = false;
    try {
        (void)failing.fetch(lattice, {});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    require(threw && !failing.stored(lattice), "An unreachable VDatum was recorded as an answer");
    chart::VdatumSeparations malformed(directory / "malformed", requests,
                                        [](const std::string&, std::stop_token) {
        return std::string(R"({"region":"CONTIGUOUS"})");
    });
    threw = false;
    try {
        (void)malformed.fetch(lattice, {});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    require(threw && !malformed.stored(lattice), "An answer without a height was recorded");
    chart::VdatumSeparations garbled(directory / "garbled", requests, [](const std::string&, std::stop_token) {
        return std::string(R"({"region":"CONTIGUOUS","t_z":"bad"})");
    });
    threw = false;
    try {
        (void)garbled.fetch(lattice, {});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    require(threw && !garbled.stored(lattice), "A malformed height was recorded as an answer");
}

// --- The loader ---------------------------------------------------------------

constexpr int fixtureZoom = 10;

struct Run {
    std::vector<chart::ReliefUpdate> updates;
    chart::ReliefUpdate last;
};

// Requests the tile pair and collects updates until one is ready.
// Centred `east` pixels east of the edge between the two fixture tiles; the
// tile nearer the centre comes first.
Run collect(chart::ReliefLoader& loader, std::counting_semaphore<1024>& available,
            const std::function<void()>& started = {}, double east = 0) {
    const auto west = chart::reliefTileBounds({fixtureZoom, 309, 378});
    const double scale = chart::worldWidth / (1 << fixtureZoom) / 512;
    const chart::View view{{west.east + east * scale, west.center().y}, scale, 0, 80};
    loader.requestViewport(view, {40, 20}, chart::Activity::idle, true);
    if (started) started();
    Run run;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    // The loader wakes once per pending update, so look for one before waiting.
    for (;;) {
        if (auto update = loader.take()) {
            run.updates.push_back(*update);
            if (update->ready) {
                run.last = std::move(*update);
                return run;
            }
        } else if (!available.try_acquire_until(deadline)) {
            throw std::runtime_error("Relief preparation did not finish");
        }
    }
}

std::uint64_t counter(chart::relief_profile::Counter which) {
    return chart::relief_profile::snapshot().counters[static_cast<std::size_t>(which)];
}

void requireModel(const chart::ReliefUpdate& update, const chart::VerticalDatumModel& model, const char* message) {
    for (const auto& [id, mesh] : update.meshes) {
        (void)id;
        require(mesh->model == model.identity(), message);
    }
}

void testLoader(const std::filesystem::path& cache) {
    using Counter = chart::relief_profile::Counter;
    for (const auto tile : {chart::ReliefTile{fixtureZoom, 309, 378}, chart::ReliefTile{fixtureZoom, 310, 378}}) {
        writeReliefTile(cache, tile);
    }
    const auto modelA = std::make_shared<const chart::VerticalDatumModel>(
        constantModel(VerticalDatum::navd88(), VerticalDatum::egm2008(), 0.5, {-75, 35, -65, 45}, "test"));

    chart::WorkerPool pool(2);
    {
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, cache, true, true, 0, [&] { available.release(); }, {modelA});
        auto run = collect(loader, available);
        require(run.last.meshes.size() == 2 && run.last.datum.text() == "Relief datum EGM2008",
                "The ETOPO fixture did not produce relief in its EGM2008 frame");
        requireModel(run.last, *modelA, "A mesh was built with the wrong model");

        // Warm and unchanged: no renormalization, rebuild or new mesh object.
        const auto built = counter(Counter::meshesBuilt), hits = counter(Counter::meshCacheHits);
        const auto normalized = counter(Counter::datumNormalized), identity = counter(Counter::datumIdentity);
        const auto samples = counter(Counter::rasterSamples);
        const auto west = chart::reliefTileBounds({fixtureZoom, 309, 378});
        const chart::View view{{west.east, west.center().y}, chart::worldWidth / (1 << fixtureZoom) / 512, 0, 80};
        for (int i = 0; i < 5; ++i) {
            require(!loader.requestViewport(view, {40, 20}, chart::Activity::idle, true),
                    "An unchanged viewport changed the visible relief tiles");
            if (const auto update = loader.take()) {
                require(update->meshes == run.last.meshes, "An unchanged viewport replaced its meshes");
            }
        }
        require(counter(Counter::meshesBuilt) == built && counter(Counter::meshCacheHits) == hits &&
                    counter(Counter::datumNormalized) == normalized && counter(Counter::datumIdentity) == identity &&
                    counter(Counter::rasterSamples) == samples,
                "An unchanged viewport renormalized or rebuilt its relief");
    }
    {
        // A new session with the same model reuses its stored meshes.
        const auto built = counter(Counter::meshesBuilt), hits = counter(Counter::meshCacheHits);
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, cache, true, true, 0, [&] { available.release(); }, {modelA});
        const auto run = collect(loader, available);
        requireModel(run.last, *modelA, "A stored mesh from another model was reused");
        require(run.last.meshes.size() == 2 && counter(Counter::meshesBuilt) == built &&
                    counter(Counter::meshCacheHits) == hits + 2,
                "Stored meshes from an identical model were not reused");
    }
    {
        // ETOPO without EGM2008 metadata has no known datum: no relief, and
        // the status says why.
        const auto unverified = cache / "unverified";
        for (const auto tile : {chart::ReliefTile{fixtureZoom, 309, 378}, chart::ReliefTile{fixtureZoom, 310, 378}}) {
            writeReliefTile(unverified, tile, false, 0, {}, false);
        }
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, unverified, true, true, 0, [&] { available.release(); }, {modelA});
        const auto run = collect(loader, available);
        require(run.last.meshes.empty() && run.last.datum.omitted == 2 &&
                    run.last.datum.text() ==
                        "Relief datum EGM2008 | some elevations lack a datum conversion (2 tiles)" &&
                    run.last.datum.unavailable == std::vector<std::string>{"ETOPO 2022"},
                "ETOPO without documented EGM2008 heights was not left out with a status: " +
                    run.last.datum.text());
    }
    {
        chart::WorkerPool singleWorker(1);
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(singleWorker, cache / "empty", true, true, 0, [&] { available.release(); });
        // Keep the CPU worker occupied so an unnecessary mesh job would stay
        // queued. Source probes and an empty viewport can finish independently.
        std::promise<void> resume;
        singleWorker.post(chart::Priority::visibleChart, [gate = resume.get_future().share()] { gate.wait(); });
        const auto run = collect(loader, available);
        const auto queued = singleWorker.snapshot().queued;
        resume.set_value();
        require(!run.last.visible.empty() && run.last.meshes.empty() &&
                    queued[static_cast<std::size_t>(chart::Priority::shownRelief)] == 0,
                "An empty relief viewport scheduled a mesh job");
    }
}

void writeCoastlineCell(const std::filesystem::path& encPath, chart::Point west, chart::Point east) {
    std::filesystem::create_directories(encPath.parent_path());
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        require(driver, "S-57 fixture driver is unavailable");
        const char* options[]{"S57_CSCL=14000", "S57_SDAT=12", nullptr};
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> cell(
            driver->Create(encPath.c_str(), 0, 0, 0, GDT_Unknown, options), GDALClose);
        require(cell != nullptr, "Cannot create the coastline fixture");
        const auto write = [&](const char* name, const OGRGeometry* geometry,
                               std::initializer_list<std::pair<const char*, int>> fields) {
            auto* layer = cell->GetLayerByName(name);
            require(layer, "Cannot find the coastline fixture layer");
            const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(
                OGRFeature::CreateFeature(layer->GetLayerDefn()), &OGRFeature::DestroyFeature);
            for (const auto& [field, value] : fields) feature->SetField(field, value);
            if (geometry) {
                require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set the coastline fixture geometry");
            } else {
                for (const auto& [field, value] : std::initializer_list<std::pair<const char*, int>>{
                         {"NAME_RCNM", 130}, {"NAME_RCID", 1}, {"ORNT", 1}, {"USAG", 1}, {"MASK", 2}}) {
                    feature->SetField(field, 1, &value);
                }
            }
            require(layer->CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write S-57 coastline fixture record");
        };
        const auto latitude = latitudeOf(west.y);
        const OGRPoint start(longitudeOf(west.x), latitude);
        const OGRPoint end(longitudeOf(east.x), latitude);
        write("ConnectedNode", &start, {{"RCNM", 120}, {"RCID", 1}, {"RVER", 1}, {"RUIN", 1}});
        write("ConnectedNode", &end, {{"RCNM", 120}, {"RCID", 2}, {"RVER", 1}, {"RUIN", 1}});
        OGRLineString edge;
        edge.addPoint(longitudeOf(std::lerp(west.x, east.x, 0.25)), latitude);
        edge.addPoint(longitudeOf(std::lerp(west.x, east.x, 0.75)), latitude);
        write("Edge", &edge, {{"RCNM", 130}, {"RCID", 1}, {"RVER", 1}, {"RUIN", 1},
            {"NAME_RCNM_0", 120}, {"NAME_RCID_0", 1}, {"ORNT_0", 255}, {"USAG_0", 255},
            {"TOPI_0", 1}, {"MASK_0", 255}, {"NAME_RCNM_1", 120}, {"NAME_RCID_1", 2},
            {"ORNT_1", 255}, {"USAG_1", 255}, {"TOPI_1", 2}, {"MASK_1", 255}});
        write("COALNE", nullptr, {{"RCID", 1}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 30}, {"RVER", 1},
            {"FIDN", 1}, {"FIDS", 1}, {"AGEN", 540}});
    }
}

void testCachedNativeRelief(const std::filesystem::path& cache) {
    using Counter = chart::relief_profile::Counter;
    const std::array tiles{chart::ReliefTile{fixtureZoom, 309, 378}, chart::ReliefTile{fixtureZoom, 310, 378}};
    const auto west = chart::reliefTileBounds(tiles.front());
    const auto east = chart::reliefTileBounds(tiles.back());
    const auto encPath = cache / "US5COAST.000";
    writeCoastlineCell(encPath, west.center(), east.center());
    const std::array cells{chart::EncReliefCell{"US5COAST", {west.west, west.south, east.east, east.north},
        {.path = encPath, .archiveIndex = std::nullopt}, 14000, 5}};
    const auto writeDem = [&](chart::ReliefTile tile, float lift) {
        const auto dem = cache / "relief-v1" / "3dep" / std::to_string(tile.zoom) / std::to_string(tile.x) /
                         (std::to_string(tile.y) + ".tif");
        writeReliefTile(cache, tile, false, lift, dem, false);
        std::ofstream(dem.string() + ".vdatum") << R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}}]})";
    };
    for (const auto tile : tiles) {
        writeReliefTile(cache, tile, false, -400, {}, false);
        writeDem(tile, -400);
    }

    chart::WorkerPool pool(2);
    const chart::View view{{west.east, west.center().y}, chart::worldWidth / (1 << fixtureZoom) / 512, 0, 80};
    const auto reopen = [&] {
        chart::ReliefLoader loader(pool, cache, true, true, 0);
        loader.requestViewport(view, {40, 20}, chart::Activity::idle, true, cells);
        loader.wait();
        auto update = loader.take();
        require(update && update->ready && update->meshes.size() == tiles.size(), "Cached relief did not reopen both tiles");
        return std::move(*update);
    };
    const auto coastline = chart::prepareCachedRelief(pool, cache, cells, {}, {});
    require(coastline.ready == tiles.size(), "Shorelines were discarded when native terrain was unavailable");
    const auto coastalBuilds = counter(Counter::meshesBuilt);
    const auto coastalView = reopen();
    require(counter(Counter::meshesBuilt) == coastalBuilds && std::ranges::all_of(coastalView.meshes, [](const auto& tile) {
        const auto& mesh = *tile.second;
        return mesh.frame == "S57:12" && mesh.indices.empty() && !mesh.shorelines.empty();
    }), "The viewer did not reuse shoreline-only meshes after native terrain was ruled out");

    for (const auto tile : tiles) writeDem(tile, 400);
    std::size_t prepared = 0;
    const auto outcome = chart::prepareCachedRelief(pool, cache, cells, {}, {},
        [&](std::size_t completed, std::size_t total, std::string_view item) {
            require(completed == ++prepared && total == 2 && item.ends_with(" prepared"),
                    "Bulk relief did not prepare a native NAVD88 mesh for every tile");
        });
    require(prepared == 2 && outcome.ready == 2 && outcome.total == 2, "Bulk relief did not report both native meshes");

    const auto built = counter(Counter::meshesBuilt), hits = counter(Counter::meshCacheHits);
    const auto update = reopen();
    require(counter(Counter::meshesBuilt) == built && counter(Counter::meshCacheHits) == hits + 2,
            "The viewer did not reuse the native meshes prepared in bulk");
    for (const auto& [id, mesh] : update.meshes) {
        (void)id;
        require(mesh->frame == "NAVD88" && mesh->model == "none" && !mesh->indices.empty() &&
                    provenance(*mesh, "USGS 3DEP").status == chart::DatumStatus::identity &&
                    provenance(*mesh, "ETOPO 2022").status == chart::DatumStatus::unavailable &&
                    std::ranges::all_of(mesh->indices, [&](auto index) { return mesh->physical.at(index) > 150; }),
                "Native relief mixed in the heights of a raster with an undocumented datum");
    }
}

void testPanKeepsStitchedRelief(const std::filesystem::path& cache) {
    const std::array tiles{chart::ReliefTile{fixtureZoom, 309, 378},
                           chart::ReliefTile{fixtureZoom, 310, 378},
                           chart::ReliefTile{fixtureZoom, 311, 378}};
    for (const auto tile : tiles) writeReliefTile(cache, tile, false, 400);
    const auto middle = chart::reliefTileBounds(tiles[1]);
    const double width = middle.east - middle.west;
    chart::View view{middle.center(), width / 512, 0, 70};
    constexpr chart::Point viewport{1100, 20};

    chart::WorkerPool pool(1);
    chart::ReliefLoader loader(pool, cache, true, false, 0);
    loader.requestViewport(view, viewport, chart::Activity::idle, true);
    loader.wait();
    const auto first = loader.take();
    require(first && first->ready && first->meshes.size() == tiles.size(), "Could not prepare the initial stitched view");

    // Keep the stitch worker occupied so the next update is the exact
    // publication the viewer can draw immediately after the pan.
    std::promise<void> release;
    auto entered = std::make_shared<std::promise<void>>();
    const auto started = entered->get_future();
    auto worker = pool.submit(chart::Priority::shownRelief, [gate = release.get_future().share(), entered] {
        entered->set_value();
        gate.wait();
    });
    require(started.wait_for(std::chrono::seconds(5)) == std::future_status::ready, "Could not hold the stitch worker");
    view.center.x += width;
    const bool changed = loader.requestViewport(view, viewport, chart::Activity::idle, true);
    const auto panned = loader.take();
    release.set_value();
    worker.get();

    require(changed && panned && !panned->ready && panned->meshes.size() == 2 &&
                std::ranges::equal(panned->meshes, std::span(first->meshes).last(2)),
            "Panning withdrew or replaced compatible relief while waiting for shared-edge stitching");
    loader.wait();
    const auto settled = loader.take();
    require(settled && settled->ready && settled->meshes.size() == 2,
            "The panned terrain did not settle after shared-edge stitching");
}

void testLevelChangeKeepsRelief(const std::filesystem::path& cache) {
    constexpr chart::View initial{{-8236257.08, 4944362.05}, 16.61608686, 30, 70};
    constexpr chart::Point viewport{1280, 800};
    const std::array changes{
        chart::View{initial.center, initial.metersPerPixel, 45, initial.tilt},
        chart::View{initial.center, initial.metersPerPixel, initial.rotation, 80},
        chart::View{initial.center, initial.metersPerPixel * 2, initial.rotation, initial.tilt},
    };
    const auto selection = chart::selectReliefTiles(initial, viewport, 0);
    require(!selection.visible.empty(), "Could not select the initial relief tiles");
    const auto oldZoom = selection.visible.front().zoom;
    writeReliefTile(cache, selection.visible.front(), false, 400);
    for (const auto& view : changes) {
        const auto replacement = chart::selectReliefTiles(view, viewport, 0);
        require(!replacement.visible.empty() && replacement.visible.front().zoom != oldZoom,
                "The camera change did not switch terrain levels");
        writeReliefTile(cache, replacement.visible.front(), false, 400);

        chart::WorkerPool pool(1);
        chart::ReliefLoader loader(pool, cache, true, false, 0);
        loader.requestViewport(initial, viewport, chart::Activity::idle, true);
        loader.wait();
        const auto first = loader.take();
        require(first && first->ready && !first->meshes.empty(), "Could not prepare initial relief");

        const auto requestPaused = [&](chart::View target) {
            std::promise<void> release;
            auto entered = std::make_shared<std::promise<void>>();
            const auto started = entered->get_future();
            auto worker = pool.submit(chart::Priority::shownRelief, [gate = release.get_future().share(), entered] {
                entered->set_value();
                gate.wait();
            });
            require(started.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
                    "Could not pause replacement terrain preparation");
            const bool changed = loader.requestViewport(target, viewport, chart::Activity::idle, true);
            auto pending = loader.take();
            release.set_value();
            worker.get();
            require(changed && pending && !pending->ready && !pending->meshes.empty(),
                    "Could not retain visible terrain with the replacement pending");
            return *std::move(pending);
        };
        const auto retained = [](const auto& preview, const auto& shown) {
            return std::ranges::all_of(preview.meshes, [&](const auto& entry) {
                return std::ranges::find(shown.meshes, entry) != shown.meshes.end();
            });
        };
        require(retained(requestPaused(view), *first),
                "Changing terrain levels dropped or mixed the visible relief while waiting for replacements");
        loader.wait();
        const auto settled = loader.take();
        require(settled && settled->ready && !settled->meshes.empty() &&
                    std::ranges::all_of(settled->meshes, [&](const auto& entry) {
                        return entry.first.zoom == replacement.visible.front().zoom;
                    }),
                "The replacement terrain did not take over the view");
        if (view.rotation != initial.rotation) {
            loader.requestViewport(initial, viewport, chart::Activity::idle, true);
            loader.wait();
            // Reverse the move after a replacement was published, but before the renderer received it.
            require(retained(requestPaused(view), *settled),
                    "Returning to the displayed terrain level dropped meshes that had never been replaced");
        }
    }
}

void testLevelChangeKeepsUnmeshedDatumFill(const std::filesystem::path& cache) {
    constexpr chart::ReliefTile original{10, 309, 378};
    constexpr chart::ReliefTile target{9, 154, 189};
    const auto bounds = chart::reliefTileBounds(original);
    const auto coverage = chart::reliefTileBounds(target);
    const auto center = bounds.center();
    const auto scale = (bounds.east - bounds.west) / 512;
    const chart::View initial{center, scale, 0, 70}, wider{center, scale * 2, 0, 70};
    constexpr chart::Point viewport{40, 20};
    require(chart::selectReliefTiles(initial, viewport, 0).visible == std::vector{original} &&
                chart::selectReliefTiles(wider, viewport, 0).visible == std::vector{target},
            "The unmeshed datum fixture did not select one tile per level");

    writeReliefTile(cache, original, false, -400, {}, false);
    writeReliefTile(cache, target, false, -400, {}, false);
    const auto enc = cache / "OFFSHORE.000";
    // The shoreline is outside both requested tiles. The tile has chart coverage but
    // the regional grid's datum is unverified and no chart geometry can fill the mesh.
    writeCoastlineCell(enc, {coverage.east + 10'000, center.y}, {coverage.east + 12'000, center.y});
    const std::array cells{chart::EncReliefCell{"OFFSHORE", coverage,
        {.path = enc, .archiveIndex = std::nullopt}, 14000, 5}};
    chart::WorkerPool pool(1);
    chart::ReliefLoader loader(pool, cache, true, false, 0);
    loader.requestViewport(initial, viewport, chart::Activity::idle, true, cells);
    loader.wait();
    const auto first = loader.take();
    require(first && first->ready && first->meshes.empty() && first->unmeshedDatumTiles == std::vector{original},
            "An omitted chart tile lost its fill protection when no mesh was prepared");

    std::promise<void> release, entered;
    const auto started = entered.get_future();
    auto worker = pool.submit(chart::Priority::visibleChart, [gate = release.get_future().share(), &entered] {
        entered.set_value();
        gate.wait();
    });
    const bool paused = started.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool changed = loader.requestViewport(wider, viewport, chart::Activity::idle, true, cells);
    const auto pending = loader.take();
    release.set_value();
    worker.get();
    require(paused && changed && pending && !pending->ready && pending->meshes.empty() &&
                pending->unmeshedDatumTiles == first->unmeshedDatumTiles,
            "Changing levels dropped empty-tile fill protection before the replacement was ready");
    loader.wait();
    const auto settled = loader.take();
    require(settled && settled->ready && settled->meshes.empty() &&
                settled->unmeshedDatumTiles == std::vector{target},
            "The settled replacement did not publish its own chart fill protection");
}

enum class PressureHandoff { recover, disable, supersede };

void testLevelPressureKeepsRelief(const std::filesystem::path& cache, PressureHandoff handoff) {
    constexpr chart::ReliefTile original{10, 500, 350};
    constexpr chart::ReliefTile target{9, 250, 175};
    const auto bounds = chart::reliefTileBounds(original);
    const auto center = bounds.center();
    const auto width = bounds.east - bounds.west;
    const chart::View initial{center, width / 512, 0, 70};
    const chart::View wider{center, 2 * initial.metersPerPixel, 0, 70};
    constexpr chart::Point viewport{40, 20};
    require(chart::selectReliefTiles(initial, viewport, 0).visible == std::vector{original} &&
                chart::selectReliefTiles(wider, viewport, 0).visible == std::vector{target},
            "The pressure fixture did not select one tile at each level");
    writeReliefTile(cache, original, false, 400);
    writeReliefTile(cache, target, false, 400);
    const auto enc = cache / "COAST.000";
    writeCoastlineCell(enc, {center.x - 500, center.y}, {center.x + 500, center.y});
    std::array cells{chart::EncReliefCell{"COAST", bounds,
        {.path = enc, .archiveIndex = std::nullopt, .fingerprint = chart::encSourcesFingerprint({enc}, {})}, 14000, 5}};

    constexpr auto MiB = 1U << 20;
    auto resources = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{
        .cpuBytes = 32 * MiB, .temporaryBytes = 16 * MiB});
    chart::WorkerPool pool(1);
    chart::ReliefLoader loader(pool, cache, true, false, 0, {}, {}, {}, resources);
    loader.requestViewport(initial, viewport, chart::Activity::idle, true, cells);
    loader.wait();
    const auto shown = loader.take();
    require(shown && shown->ready && shown->meshes.size() == 1 && !shown->meshes.front().second->indices.empty() &&
                !shown->meshes.front().second->shorelines.empty(),
            "Could not prepare the initial terrain before resource pressure");

    auto busy = resources->tryReserve(chart::ResourceKind::decodedChart, 13 * MiB, chart::Priority::visibleChart);
    require(busy && resources->snapshot().pressured(), "The fixture must be under CPU pressure");
    std::promise<void> release;
    auto entered = std::make_shared<std::promise<void>>();
    const auto started = entered->get_future();
    auto worker = pool.submit(chart::Priority::shownRelief, [gate = release.get_future().share(), entered] {
        entered->set_value();
        gate.wait();
    });
    const bool startedWorker = started.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool changed = loader.requestViewport(wider, viewport, chart::Activity::idle, true, cells);
    const auto pending = loader.take();
    release.set_value();
    worker.get();
    require(startedWorker && changed && pending && !pending->ready && pending->meshes == shown->meshes,
            "An overlapping terrain level disappeared under resource pressure");

    loader.wait();
    const auto limited = loader.take();
    require(limited && limited->ready && limited->resourceLimited != 0 && limited->meshes == shown->meshes,
            "A denied allocation withdrew the last compatible terrain level");

    if (handoff == PressureHandoff::supersede) {
        const auto successor = cache / "updated" / enc.filename();
        writeCoastlineCell(successor, {center.x - 250, center.y}, {center.x + 500, center.y});
        cells.front().source = {.path = successor, .archiveIndex = std::nullopt,
                                .fingerprint = chart::encSourcesFingerprint({successor}, {})};
        loader.requestViewport(wider, viewport, chart::Activity::idle, true, cells);
        const auto superseded = loader.take();
        require(superseded && superseded->meshes.empty(), "Resource pressure retained a superseded ENC preview");
    } else if (handoff == PressureHandoff::disable) {
        loader.requestViewport(wider, viewport, chart::Activity::idle, false, cells);
        const auto disabled = loader.take();
        require(disabled && disabled->meshes.empty(), "Resource pressure retained a disabled relief preview");
    } else {
        busy.reset();
        require(!loader.requestViewport(wider, viewport, chart::Activity::idle, true, cells),
                "Stationary resource recovery changed the terrain selection");
        loader.wait();
        const auto recovered = loader.take();
        require(recovered && recovered->ready && recovered->resourceLimited == 0 && recovered->meshes.size() == 1 &&
                    recovered->meshes.front().first == target,
                "The complete replacement did not take over after resources were released");
    }
}

enum class LocalReliefPreview { coastline, partialRaster, completeRaster };

void testReliefPreviewCoverage(const std::filesystem::path& cache, LocalReliefPreview local) {
    using Counter = chart::relief_profile::Counter;
    constexpr chart::ReliefTile original{10, 500, 350};
    constexpr chart::ReliefTile target{9, 250, 175};
    const auto bounds = chart::reliefTileBounds(original);
    const auto center = bounds.center();
    const auto scale = (bounds.east - bounds.west) / 512;
    const chart::View initial{center, scale, 0, 70};
    const chart::View wider{center, scale * 2, 0, 70};
    constexpr chart::Point viewport{40, 20};
    require(chart::selectReliefTiles(initial, viewport, 0).visible == std::vector{original} &&
                chart::selectReliefTiles(wider, viewport, 0).visible == std::vector{target},
            "The coverage fixture did not select a single tile at each level");
    writeReliefTile(cache, original, false, 400);
    std::vector<chart::EncReliefCell> cells;
    if (local == LocalReliefPreview::coastline) {
        const auto enc = cache / "COAST.000";
        writeCoastlineCell(enc, {center.x - 500, center.y}, {center.x + 500, center.y});
        cells.push_back({"COAST", bounds, {.path = enc, .archiveIndex = std::nullopt}, 14000, 5});
    } else {
        constexpr chart::ReliefTile ancestor{8, 125, 87};
        writeReliefTile(cache, ancestor, false, 400);
        if (local == LocalReliefPreview::partialRaster) {
            const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(GDALDataset::Open(
                reliefPath(cache, ancestor).c_str(), GDAL_OF_RASTER | GDAL_OF_UPDATE), GDALClose);
            require(raster != nullptr, "Could not open the ancestor raster fixture");
            const auto columns = raster->GetRasterXSize() / 4;
            const auto rows = raster->GetRasterYSize();
            std::vector<float> mask(static_cast<std::size_t>(columns) * rows, noElevation);
            auto* band = raster->GetRasterBand(1);
            require(band->SetNoDataValue(noElevation) == CE_None &&
                        band->RasterIO(GF_Write, 0, 0, columns, rows, mask.data(), columns, rows, GDT_Float32,
                                       0, 0) == CE_None,
                    "Could not leave part of the ancestor raster uncovered");
        }
    }

    std::mutex transportMutex;
    std::condition_variable_any transport;
    bool allowDownload = false;
    const chart::ReliefDownload download = [&](std::string_view, const std::filesystem::path& destination,
                                               std::stop_token stop) {
        std::unique_lock lock(transportMutex);
        if (!transport.wait(lock, stop, [&] { return allowDownload; })) return;
        lock.unlock();
        writeReliefTile(cache, target, true, 400, destination);
    };
    chart::WorkerPool pool(1);
    std::counting_semaphore<1024> available{0};
    chart::ReliefLoader loader(pool, cache, false, false, 0, [&] { available.release(); }, {},
                              {.download = download, .providers = chart::parseReliefProviders("etopo")});
    loader.requestViewport(initial, viewport, chart::Activity::idle, true);
    loader.wait();
    const auto shown = loader.take();
    require(shown && shown->ready && shown->meshes.size() == 1 && !shown->meshes.front().second->indices.empty(),
            "Could not prepare the initial terrain surface");

    const auto published = counter(Counter::meshesPublished);
    const auto triangles = counter(Counter::trianglesBuilt);
    loader.requestViewport(wider, viewport, chart::Activity::idle, true, cells);
    bool sawReplacement = false;
    const auto checkPending = [&] {
        if (auto update = loader.take()) {
            require(!update->ready, "The view settled before the raster arrived");
            if (update->meshes == shown->meshes) return;
            require(local == LocalReliefPreview::completeRaster && update->meshes.size() == 1 &&
                        update->meshes.front().first == target && !update->meshes.front().second->indices.empty(),
                    "An incomplete preview replaced visible terrain while the raster was pending");
            sawReplacement = true;
        }
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (counter(Counter::meshesPublished) == published) {
        checkPending();
        if (counter(Counter::meshesPublished) == published) {
            require(available.try_acquire_until(deadline), "The local preview was not prepared before the raster");
        }
    }
    checkPending();
    const auto localTriangles = counter(Counter::trianglesBuilt) - triangles;
    require((local != LocalReliefPreview::coastline) == (localTriangles > 0),
            "The local preview used an unexpected surface type");
    require((local == LocalReliefPreview::completeRaster) == sawReplacement,
            "A complete local surface was not displayed before the raster arrived");

    {
        const std::lock_guard lock(transportMutex);
        allowDownload = true;
    }
    transport.notify_all();
    loader.wait();
    const auto settled = loader.take();
    require(settled && settled->ready && settled->meshes.size() == 1 && settled->meshes.front().first == target &&
                !settled->meshes.front().second->indices.empty(),
            "The new terrain surface did not take over after the raster arrived");
    const auto settledTriangles = settled->meshes.front().second->indices.size() / 3;
    require(local == LocalReliefPreview::completeRaster ? localTriangles == settledTriangles :
                                                        localTriangles < settledTriangles,
            "The local preview did not have the expected surface coverage");
}

void testChangedNeighborRestitchesGroup(const std::filesystem::path& cache) {
    const std::array tiles{chart::ReliefTile{fixtureZoom, 309, 378},
                           chart::ReliefTile{fixtureZoom, 310, 378},
                           chart::ReliefTile{fixtureZoom, 311, 378}};
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        writeReliefTile(cache, tiles[i], false, 300.F + 200.F * static_cast<float>(i));
    }
    const auto west = chart::reliefTileBounds(tiles.front());
    const auto middle = chart::reliefTileBounds(tiles[1]);
    const double width = middle.east - middle.west;
    const auto center = west.center();
    const double inset = width * 0.1;
    const auto enc = cache / "US5COAST.000";
    writeCoastlineCell(enc, {center.x - inset, center.y}, {center.x + inset, center.y});
    const std::array cells{chart::EncReliefCell{"US5COAST",
        {center.x - inset, center.y - inset, center.x + inset, center.y + inset},
        {.path = enc, .archiveIndex = std::nullopt}, 14000, 5}};

    chart::View view{middle.center(), width / 512, 0, 70};
    constexpr chart::Point viewport{1100, 20};
    chart::WorkerPool pool(1);
    chart::ReliefLoader loader(pool, cache, true, false, 0);
    loader.requestViewport(view, viewport, chart::Activity::idle, true);
    loader.wait();
    const auto initial = loader.take();
    require(initial && initial->ready && initial->meshes.size() == tiles.size(), "Could not prepare the stitched group");

    // Load the ENC that invalidates the west tile, and hold the worker before
    // it can replace the mesh or restitch its neighbors.
    std::promise<void> startEnc, resume;
    auto beforeEnc = pool.submit(chart::Priority::shownRelief, [gate = startEnc.get_future().share()] { gate.wait(); });
    loader.requestViewport(view, viewport, chart::Activity::idle, true, cells);
    const auto entered = std::make_shared<std::promise<void>>();
    const auto started = entered->get_future();
    auto afterEnc = pool.submit(chart::Priority::shownRelief, [gate = resume.get_future().share(), entered] {
        entered->set_value();
        gate.wait();
    });
    const auto before = counter(chart::relief_profile::Counter::encPrepared);
    startEnc.set_value();
    require(started.wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
                counter(chart::relief_profile::Counter::encPrepared) == before + 1,
            "Could not pause with the replacement relief inputs ready");

    view.center.x += width * 0.5;
    const bool changed = loader.requestViewport(view, viewport, chart::Activity::idle, true, cells);
    const auto interim = loader.take();
    require(changed && interim && !interim->ready && interim->meshes.size() == 2 &&
                std::ranges::find(interim->visible, tiles.front()) != interim->visible.end(),
            "Changing a visible neighbor did not yield both compatible local meshes");
    require(interim->meshes[0].first == tiles[1] && interim->meshes[1].first == tiles[2] &&
                interim->meshes[0].second != initial->meshes[1].second &&
                interim->meshes[1].second != initial->meshes[2].second,
            "The preview mixed local and previously stitched variants across a shared edge");
    resume.set_value();
    beforeEnc.get();
    afterEnc.get();
    loader.wait();
}

// Without charts a tile's frame is EGM2008: VDatum is asked for EGM2008
// alone, once per node, and its answers serve later sessions offline.
void testVdatumLoader(const std::filesystem::path& cache) {
    using Counter = chart::relief_profile::Counter;
    const auto writeTiles = [](const std::filesystem::path& root) {
        for (const auto tile : {chart::ReliefTile{fixtureZoom, 309, 378}, chart::ReliefTile{fixtureZoom, 310, 378}}) {
            writeReliefTile(root, tile);
            const auto dem = root / "relief-v1" / "3dep" / std::to_string(tile.zoom) / std::to_string(tile.x) /
                             (std::to_string(tile.y) + ".tif");
            writeReliefTile(root, tile, false, 0, dem, false);
            std::ofstream(dem.string() + ".vdatum") << R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}}]})";
        }
    };
    writeTiles(cache);
    chart::WorkerPool pool(2);
    std::string model;
    {
        FakeVdatum vdatum;
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, cache, false, true, 0, [&] { available.release(); },
                                   {{}, vdatum.transport()}, {.providers = chart::parseReliefProviders("etopo,3dep")});
        const auto run = collect(loader, available);
        require(run.last.meshes.size() == 2 && run.last.datum.text() == "Relief datum EGM2008",
                "Relief with VDatum on demand did not finish in its EGM2008 frame: " + run.last.datum.text());
        for (const auto& [id, mesh] : run.last.meshes) {
            (void)id;
            require(mesh->frame == "EGM2008" && mesh->model != "none" &&
                        provenance(*mesh, "USGS 3DEP").status == chart::DatumStatus::transformed,
                    "3DEP was not moved into EGM2008 with VDatum's answers");
        }
        model = run.last.meshes.front().second->model;
        require(!vdatum.urls.empty() && vdatum.count("s_v_frame=MLLW") == 0 &&
                    vdatum.urls.size() == std::set(vdatum.urls.begin(), vdatum.urls.end()).size(),
                "A tile without charts asked VDatum for MLLW, or asked a node twice");
    }
    {
        FakeVdatum unused;
        const auto hits = counter(Counter::meshCacheHits);
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, cache, true, true, 0, [&] { available.release(); },
                                   {{}, unused.transport()});
        const auto run = collect(loader, available);
        require(unused.urls.empty() && run.last.meshes.size() == 2 && run.last.meshes.front().second->model == model &&
                    counter(Counter::meshCacheHits) == hits + 2,
                "An offline session did not reuse VDatum's recorded answers and the meshes built with them");
    }
    {
        // Offline, with no recorded answers: 3DEP is left out, and the status says so.
        const auto fresh = cache / "fresh";
        writeTiles(fresh);
        FakeVdatum unused;
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, fresh, true, true, 0, [&] { available.release(); },
                                   {{}, unused.transport()});
        const auto run = collect(loader, available);
        require(unused.urls.empty() && run.last.datum.unavailable == std::vector<std::string>{"USGS 3DEP"} &&
                    run.last.datum.text() ==
                        "Relief datum EGM2008 | some elevations lack a datum conversion (2 tiles)",
                "Offline relief without VDatum answers did not leave 3DEP out with a status: " +
                    run.last.datum.text());
    }
    {
        // The grid covers only part of the western tile. Missing remote
        // samples must not hide the locally supported part of the DEM.
        const auto fresh = cache / "local-partial";
        writeTiles(fresh);
        const auto westTile = chart::ReliefTile{fixtureZoom, 309, 378};
        const auto west = chart::reliefTileBounds(westTile);
        const chart::Bounds coverage{longitudeOf(west.west), latitudeOf(west.south),
                                     longitudeOf(west.center().x), latitudeOf(west.north)};
        const auto local = std::make_shared<const chart::VerticalDatumModel>(
            constantModel(VerticalDatum::navd88(), VerticalDatum::egm2008(), 0.5, coverage, "local"));
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, fresh, true, false, 0, [&] { available.release(); }, {.local = local});
        const auto run = collect(loader, available);
        require(run.last.meshes.size() == 2 && run.last.meshes.front().first == westTile &&
                    provenance(*run.last.meshes.front().second, "USGS 3DEP").status == chart::DatumStatus::partial &&
                    provenance(*run.last.meshes.back().second, "USGS 3DEP").status == chart::DatumStatus::unavailable,
                "An incomplete local grid failed to supply compatible elevations while offline");
    }
    {
        const auto fresh = cache / "failed-offline-probe";
        writeTiles(fresh);
        std::atomic_size_t probes{};
        chart::VdatumCachePolicy policy;
        policy.now = [&] {
            if (++probes <= 2) throw std::runtime_error("Simulated VDatum cache probe failure");
            return std::chrono::system_clock::now();
        };
        FakeVdatum unused;
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, fresh, true, true, 0, [&] { available.release(); },
                                   {.vdatum = unused.transport(), .vdatumRetry = std::chrono::milliseconds(5),
                                    .vdatumPolicy = std::move(policy)});
        const auto run = collect(loader, available);
        require(run.last.meshes.size() == 2, "A failed offline VDatum probe must not block usable terrain");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        require(probes == 2, "Offline relief retried a failed VDatum cache probe");
    }
    {
        // VDatum down at first: relief goes ahead without it, and every tile
        // asks again once the retry delay has passed.
        const auto outage = cache / "outage";
        writeTiles(outage);
        FakeVdatum vdatum;
        vdatum.unreachable = true;
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, outage, false, true, 0, [&] { available.release(); },
                                   {{}, vdatum.transport(), 8, std::chrono::milliseconds(20)},
                                   {.providers = chart::parseReliefProviders("etopo,3dep")});
        const auto run = collect(loader, available);
        require(run.last.datum.unavailable == std::vector<std::string>{"USGS 3DEP"},
                "Relief did not go ahead without an unreachable VDatum: " + run.last.datum.text());
        vdatum.unreachable = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        for (bool recovered = false; !recovered;) {
            if (auto update = loader.take()) {
                recovered = update->ready && update->meshes.size() == 2 && update->datum.unavailable.empty();
            } else {
                require(available.try_acquire_until(deadline), "Tiles did not ask VDatum again after it recovered");
            }
        }
    }
    {
        // VDatum keeps failing for the eastern tile alone, which needs the
        // node at 70.5° W and comes first: the western tile still recovers.
        const auto stuck = cache / "stuck";
        writeTiles(stuck);
        FakeVdatum vdatum;
        vdatum.unreachable = true;
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, stuck, false, true, 0, [&] { available.release(); },
                                   {{}, vdatum.transport(), 8, std::chrono::milliseconds(20)},
                                   {.providers = chart::parseReliefProviders("etopo,3dep")});
        const auto run = collect(loader, available, {}, 10);
        require(run.last.meshes.size() == 2 && run.last.datum.omitted == 2,
                "Relief did not go ahead without an unreachable VDatum");
        vdatum.unreachableEastOf = -70.75;
        vdatum.unreachable = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        for (bool recovered = false; !recovered;) {
            if (auto update = loader.take()) {
                recovered = update->ready && update->meshes.size() == 2 && update->datum.omitted == 1;
            } else {
                require(available.try_acquire_until(deadline),
                        "A tile that VDatum keeps failing held back another that it serves");
            }
        }
    }
}

void testProgressiveLoader(const std::filesystem::path& cache, bool benchmark = false) {
    using Clock = std::chrono::steady_clock;
    using Counter = chart::relief_profile::Counter;
    const chart::ReliefTile westId{fixtureZoom, 309, 378}, eastId{fixtureZoom, 310, 378};
    for (const auto tile : {westId, eastId}) {
        writeReliefTile(cache, tile);
        const auto dem = cache / "relief-v1" / "3dep" / std::to_string(tile.zoom) / std::to_string(tile.x) /
                         (std::to_string(tile.y) + ".tif");
        writeReliefTile(cache, tile, false, 100, dem, false);
        std::ofstream(dem.string() + ".vdatum") << R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}}]})";
    }
    const auto west = chart::reliefTileBounds(westId);
    const auto scale = (west.east - west.west) / 512;
    const chart::View view{{west.east, west.center().y}, scale, 0, 80};
    const chart::Point viewport{40, 20};
    FakeVdatum fake;
    std::mutex mutex;
    std::condition_variable_any gate;
    std::binary_semaphore requested{0};
    bool started = false, permitted = false;
    const auto transport = [&](const std::string& url, std::stop_token stop) {
        std::unique_lock lock(mutex);
        if (!started) {
            started = true;
            requested.release();
        }
        if (!gate.wait(lock, stop, [&] { return permitted; })) throw std::runtime_error("Fixture canceled");
        lock.unlock();
        return fake(url);
    };
    chart::WorkerPool pool(benchmark ? 1 : 2);
    std::counting_semaphore<1024> available{0};
    const auto deadline = [&] { return Clock::now() + std::chrono::seconds(15); };
    const auto receive = [&](chart::ReliefLoader& loader, const auto& wanted) {
        const auto until = deadline();
        for (;;) {
            if (auto update = loader.take(); update && wanted(*update)) return std::move(*update);
            require(available.try_acquire_until(until), "Expected relief update did not arrive");
        }
    };
    const auto begun = Clock::now();
    const auto built = counter(Counter::meshesBuilt);
    auto firstUsable = begun, refinedAt = begun;
    std::size_t updatedTiles = 0;
    {
        chart::ReliefLoader loader(pool, cache, false, false, 0, [&] { available.release(); }, {{}, transport},
                                   {.providers = chart::parseReliefProviders("etopo,3dep")});
        loader.requestViewport(view, viewport, chart::Activity::idle, true);
        require(requested.try_acquire_until(deadline()), "Visible relief did not queue a datum transfer");
        const auto preview = receive(loader, [](const auto& update) { return update.meshes.size() == 2; });
        firstUsable = Clock::now();
        require(!preview.ready, "The compatible preview was not published before the provider replied");
        for (const auto& [id, mesh] : preview.meshes) {
            (void)id;
            require(provenance(*mesh, "ETOPO 2022").status == chart::DatumStatus::identity &&
                    provenance(*mesh, "USGS 3DEP").status == chart::DatumStatus::unavailable,
                    "The preview fused elevations without a datum transformation");
        }
        auto chartJob = pool.submit(chart::Priority::visibleChart, [] {});
        require(chartJob.wait_until(deadline()) == std::future_status::ready,
                "A remote datum request blocked the chart worker");
        if (pool.size() > 1) {
            // Make both workers eligible for lower-priority work so another
            // reservation cannot mask the one being tested.
            pool.reserve(chart::Priority::visibleChart, 0);
            std::binary_semaphore busy{0}, release{0};
            auto occupied = pool.submit(chart::Priority::nearbyChart, [&] {
                busy.release();
                release.acquire();
            });
            const bool startedNearby = busy.try_acquire_until(deadline());
            auto spare = pool.submit(chart::Priority::nearbyChart, [] {});
            const bool usedSpare = spare.wait_until(deadline()) == std::future_status::ready;
            release.release();
            occupied.get();
            spare.get();
            require(startedNearby && usedSpare, "A pending datum transfer held a lower-priority worker slot");
        }
        for (int i = 0; i < 20; ++i) {
            require(!loader.requestViewport(view, viewport, chart::Activity::idle, true),
                    "An unchanged view replaced the relief tile selection");
        }
        const auto rebuilds = counter(Counter::meshesBuilt) - built;
        if (!benchmark) require(rebuilds == 2, "Initial relief did not coalesce the local cache probes");
        {
            const std::lock_guard lock(mutex);
            permitted = true;
        }
        gate.notify_all();
        const auto refined = receive(loader, [](const auto& update) { return update.ready; });
        refinedAt = Clock::now();
        require(refined.meshes.size() == 2 && refined.datum.omitted == 0,
                "Refined relief still omitted a source after VDatum supplied the transform");
        for (std::size_t index = 0; index < refined.meshes.size(); ++index) {
            const auto& [id, mesh] = refined.meshes[index];
            require(id == preview.meshes[index].first && mesh != preview.meshes[index].second &&
                        provenance(*mesh, "USGS 3DEP").status == chart::DatumStatus::transformed,
                    "Datum refinement did not replace the affected tile in place");
            ++updatedTiles;
        }
    }
    const auto warmStart = Clock::now();
    auto warmAt = warmStart;
    double unchangedUs = 0, panUs = 0;
    const auto hits = counter(Counter::meshCacheHits);
    const auto coldBuilds = counter(Counter::meshesBuilt);
    {
        chart::ReliefLoader loader(pool, cache, true, false, 0, [&] { available.release(); });
        loader.requestViewport(view, viewport, chart::Activity::idle, true);
        const auto warm = receive(loader, [](const auto& update) { return update.ready; });
        warmAt = Clock::now();
        require(warm.meshes.size() == 2, "Warm interactive relief did not return both tiles");
        if (!benchmark) {
            require(counter(Counter::meshCacheHits) == hits + 2 && counter(Counter::meshesBuilt) == coldBuilds,
                    "Warm interactive relief did not reuse both complete meshes");
        }
        if (benchmark) {
            const auto requestTime = [&](bool pan) {
                constexpr int samples = 4000;
                const auto start = Clock::now();
                for (int sample = 0; sample < samples; ++sample) {
                    auto shown = view;
                    if (pan && sample % 2 == 0) shown.center.x += 2 * scale;
                    loader.requestViewport(shown, viewport, chart::Activity::idle, true);
                }
                return std::chrono::duration<double, std::micro>(Clock::now() - start).count() / samples;
            };
            unchangedUs = requestTime(false);
            panUs = requestTime(true);
        }
    }
    if (benchmark) {
        const auto milliseconds = [](Clock::duration time) { return std::chrono::duration<double, std::milli>(time).count(); };
        std::cout << "Progressive fixture zoom " << fixtureZoom << " | " << updatedTiles << " refined tiles | "
                  << milliseconds(firstUsable - begun) << " ms to first usable pair | "
                  << milliseconds(refinedAt - begun) << " ms to complete refinement | "
                  << milliseconds(warmAt - warmStart) << " ms to warm offline reopen | "
                  << unchangedUs << " us per unchanged request | " << panUs << " us per small pan\n"
                  << chart::relief_profile::report(chart::relief_profile::snapshot()) << '\n';
    }
}

void testReliefResourceRecovery(const std::filesystem::path& cache) {
    const chart::ReliefTile id{fixtureZoom, 309, 378};
    writeReliefTile(cache, id);
    writeReliefTile(cache, {id.zoom, id.x + 1, id.y});
    const auto bounds = chart::reliefTileBounds(id);
    const chart::View view{bounds.center(), (bounds.east - bounds.west) / 512, 0, 80};
    const chart::Point viewport{40, 20};
    const auto encPath = cache / "US5PRESS.000";
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        require(driver, "S-57 fixture driver is unavailable");
        const char* options[]{"S57_CSCL=14000", "S57_SDAT=12", nullptr};
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> cell(
            driver->Create(encPath.c_str(), 0, 0, 0, GDT_Unknown, options), GDALClose);
        require(cell != nullptr, "Cannot create an ENC relief pressure fixture");
        const auto write = [&](const char* name, std::initializer_list<std::pair<const char*, int>> fields,
                               const OGRPoint* geometry = nullptr) {
            auto* layer = cell->GetLayerByName(name);
            require(layer, "Cannot find an ENC relief pressure fixture layer");
            const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(
                OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
            for (const auto& [field, value] : fields) feature->SetField(field, value);
            if (geometry) require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot add fixture sounding geometry");
            else {
                const auto link = [&](const char* field, int value) { feature->SetField(field, 1, &value); };
                link("NAME_RCNM", 110);
                link("NAME_RCID", 1);
                link("ORNT", 255);
                link("USAG", 255);
                link("MASK", 255);
            }
            require(layer->CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write fixture sounding");
        };
        const OGRPoint point(longitudeOf(view.center.x), latitudeOf(view.center.y));
        write("IsolatedNode", {{"RCNM", 110}, {"RCID", 1}, {"RVER", 1}, {"RUIN", 1}}, &point);
        write("WRECKS", {{"RCID", 1}, {"PRIM", 1}, {"GRUP", 2}, {"OBJL", 159}, {"RVER", 1}, {"FIDN", 1},
                         {"FIDS", 1}, {"AGEN", 540}, {"VALSOU", 5}});
    }
    const auto model = std::make_shared<const chart::VerticalDatumModel>(
        constantModel(VerticalDatum::egm2008(), mllw(), 1.0, {-75, 35, -65, 45}));
    for (bool encBlocked : {false, true}) {
        constexpr auto MiB = 1U << 20;
        auto resources = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{
            .cpuBytes = 32 * MiB, .temporaryBytes = 16 * MiB});
        auto busy = resources->tryReserve(encBlocked ? chart::ResourceKind::preparation : chart::ResourceKind::decodedChart,
                                          (encBlocked ? 9 : 12) * MiB);
        auto unrelated = resources->tryReserve(chart::ResourceKind::elevation, encBlocked ? 0 : MiB);
        require(busy && unrelated && !resources->snapshot().pressured(),
                "The resource fixture must be below global pressure");
        chart::EncReliefSources enc;
        if (encBlocked) {
            chart::Chart cell;
            cell.name = "US5PRESS";
            cell.bounds = bounds;
            cell.encSource.path = encPath;
            enc.add(cell);
        }
        chart::WorkerPool pool(1);
        std::counting_semaphore<1024> available{0};
        chart::ReliefLoader loader(pool, cache, true, false, 0, [&] { available.release(); }, {model}, {}, resources);
        auto currentView = view;
        if (!encBlocked) currentView.center.x = bounds.east;
        const auto receive = [&](const auto& wanted) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            for (;;) {
                if (auto update = loader.take(); update && wanted(*update)) return std::move(*update);
                require(available.try_acquire_until(deadline), "Relief did not finish after a resource change");
            }
        };
        loader.requestViewport(currentView, viewport, chart::Activity::idle, true, enc);
        const auto limited = receive([](const auto& update) { return update.ready && update.resourceLimited != 0; });
        require(encBlocked ? limited.meshes.size() == 1 && limited.meshes.front().second->frame == VerticalDatum::egm2008().id
                           : limited.meshes.empty() && limited.resourceLimited == 2,
                "Relief did not retain the expected fallback while resources were reserved");
        if (!encBlocked) {
            const auto rejected = resources->snapshot().rejected;
            for (int i = 0; i < 3; ++i) {
                loader.requestViewport(currentView, viewport, chart::Activity::idle, true, enc);
                pool.submit(chart::Priority::visibleRelief, [] {}).get();
            }
            require(resources->snapshot().rejected == rejected,
                    "Rejected relief jobs retried each other without any newly available memory");
            unrelated.reset();
            loader.requestViewport(currentView, viewport, chart::Activity::idle, true, enc);
            pool.submit(chart::Priority::visibleRelief, [] {}).get();
            require(resources->snapshot().rejected == rejected,
                    "A temporary reservation release retried a job limited by mesh residency");
        }
        busy.reset();
        require(!loader.requestViewport(currentView, viewport, chart::Activity::idle, true, enc),
                "Releasing resources changed the stationary tile selection");
        const auto recovered = receive([](const auto& update) { return update.ready && update.resourceLimited == 0; });
        const auto frame = VerticalDatum::egm2008();
        require(recovered.meshes.size() == (encBlocked ? 1 : 2) && std::ranges::all_of(recovered.meshes,
                    [&](const auto& mesh) { return mesh.second->frame == frame.id; }),
                "Released reservations did not restore the expected relief datum frame");
    }
}

// ETOPO downloads fail at first: relief goes ahead with 3DEP alone, and each
// tile downloads ETOPO again once the retry delay has passed. A tile whose
// downloads keep failing does not hold back the other.
void testRasterRetry(const std::filesystem::path& cache) {
    for (const auto tile : {chart::ReliefTile{fixtureZoom, 309, 378}, chart::ReliefTile{fixtureZoom, 310, 378}}) {
        const auto dem = cache / "relief-v1" / "3dep" / std::to_string(tile.zoom) / std::to_string(tile.x) /
                         (std::to_string(tile.y) + ".tif");
        writeReliefTile(cache, tile, false, 0, dem, false);
        std::ofstream(dem.string() + ".vdatum") << R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}}]})";
    }
    std::atomic<bool> down{true};
    std::atomic<int> failing{-1}; // The x of a tile whose downloads still fail.
    const chart::ReliefDownload download = [&](std::string_view, const std::filesystem::path& destination,
                                               std::stop_token) {
        // Staged as <cache>/relief-v1/etopo/<zoom>/<x>/<staging>/<y>.nc.
        const auto column = destination.parent_path().parent_path();
        const chart::ReliefTile tile{std::stoi(column.parent_path().filename()), std::stoi(column.filename()),
                                     std::stoi(destination.stem())};
        if (down || tile.x == failing) throw std::runtime_error("ETOPO is unreachable");
        writeReliefTile(cache, tile, true, 0, destination);
    };
    const auto model = std::make_shared<const chart::VerticalDatumModel>(
        constantModel(VerticalDatum::navd88(), VerticalDatum::egm2008(), 0.5, {-75, 35, -65, 45}, "test"));
    chart::WorkerPool pool(2);
    std::counting_semaphore<1024> available{0};
    chart::ReliefLoader loader(pool, cache, false, true, 0, [&] { available.release(); }, {model},
                               {download, std::chrono::milliseconds(20), chart::parseReliefProviders("etopo,3dep")});
    const auto etopo = [](const chart::ReliefUpdate& update, int x) {
        return std::ranges::any_of(update.meshes, [&](const auto& entry) {
            return entry.first.x == x && std::ranges::any_of(entry.second->provenance, [](const auto& record) {
                       return record.source == "ETOPO 2022";
                   });
        });
    };
    // The eastern tile is nearer the centre, so it comes first.
    const auto run = collect(loader, available, {}, 10);
    require(!etopo(run.last, 309) && !etopo(run.last, 310), "Relief did not go ahead without ETOPO");
    const auto until = [&](const std::function<bool(const chart::ReliefUpdate&)>& done, const std::string& message) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        for (;;) {
            if (auto update = loader.take()) {
                if (update->ready && done(*update)) return;
            } else {
                require(available.try_acquire_until(deadline), message);
            }
        }
    };
    failing = 310;
    down = false;
    until([&](const auto& update) { return etopo(update, 309); },
          "A tile whose ETOPO download keeps failing held back another");
    failing = -1;
    until([&](const auto& update) { return etopo(update, 309) && etopo(update, 310); },
          "Tiles did not download ETOPO again after it recovered");
}

// --- S-57 sounding datums -----------------------------------------------------

struct Cell {
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset{nullptr, &GDALClose};

    Cell() {
        auto* driver = GetGDALDriverManager()->GetDriverByName("Memory");
        require(driver, "The GDAL Memory vector driver is unavailable");
        dataset.reset(driver->Create("", 0, 0, 0, GDT_Unknown, nullptr));
        require(dataset != nullptr, "Cannot create an in-memory S-57 cell");
    }

    void header(std::optional<int> soundingDatum, int heightDatum) {
        auto* layer = dataset->CreateLayer("DSID", nullptr, wkbNone, nullptr);
        for (const auto* name : {"DSPM_SDAT", "DSPM_VDAT"}) {
            OGRFieldDefn field(name, OFTInteger);
            layer->CreateField(&field);
        }
        for (const auto* name : {"DSID_EDTN", "DSID_UPDN", "DSID_UADT"}) {
            OGRFieldDefn field(name, OFTString);
            layer->CreateField(&field);
        }
        OGRFeature feature(layer->GetLayerDefn());
        if (soundingDatum) feature.SetField("DSPM_SDAT", *soundingDatum);
        feature.SetField("DSPM_VDAT", heightDatum);
        feature.SetField("DSID_EDTN", "3");
        feature.SetField("DSID_UPDN", "2");
        feature.SetField("DSID_UADT", "20260101");
        require(layer->CreateFeature(&feature) == OGRERR_NONE, "Cannot write the DSID fixture");
    }

    // Data coverage (M_COVR with CATCOV 1).
    void coverage(chart::Bounds box) {
        auto* layer = dataset->CreateLayer("M_COVR", nullptr, wkbPolygon, nullptr);
        OGRFieldDefn field("CATCOV", OFTInteger);
        layer->CreateField(&field);
        OGRFeature feature(layer->GetLayerDefn());
        feature.SetField("CATCOV", 1);
        auto area = polygon(std::array{chart::Point{box.west, box.south}, chart::Point{box.east, box.south},
                                       chart::Point{box.east, box.north}, chart::Point{box.west, box.north}});
        feature.SetGeometry(&area);
        require(layer->CreateFeature(&feature) == OGRERR_NONE, "Cannot write the coverage fixture");
    }

    void areas(const char* name, std::span<const std::pair<chart::Bounds, int>> boxes) {
        auto* layer = dataset->CreateLayer(name, nullptr, wkbPolygon, nullptr);
        OGRFieldDefn field("VERDAT", OFTInteger);
        layer->CreateField(&field);
        for (const auto& [box, verdat] : boxes) {
            OGRFeature feature(layer->GetLayerDefn());
            feature.SetField("VERDAT", verdat);
            auto area = polygon(std::array{chart::Point{box.west, box.south}, chart::Point{box.east, box.south},
                                           chart::Point{box.east, box.north}, chart::Point{box.west, box.north}});
            feature.SetGeometry(&area);
            require(layer->CreateFeature(&feature) == OGRERR_NONE, "Cannot write an area fixture");
        }
    }
};

void testEncSoundingDatums() {
    {
        // DSPM_SDAT gives the cell's sounding datum; M_SDAT areas override it.
        // Height datums (DSPM_VDAT, M_VDAT) never describe soundings.
        Cell cell;
        cell.header(12, 16);
        const std::array<std::pair<chart::Bounds, int>, 2> soundings{{{{0, 0, 1, 1}, 23}, {{2, 0, 3, 1}, 24}}};
        const std::array<std::pair<chart::Bounds, int>, 1> heights{{{{-10, -10, 10, 10}, 3}}};
        cell.areas("M_SDAT", soundings);
        cell.areas("M_VDAT", heights);
        const std::array positions{chart::Point{0.5, 0.5}, chart::Point{1.5, 0.5}, chart::Point{2.5, 0.5},
                                   chart::Point{5, 5}};
        std::vector<std::uint16_t> indices;
        const auto info = chart::readEncSoundingDatums(*cell.dataset, "US5TEST", positions, &indices);
        require(info.soundings.size() == 3 && info.soundings[0] == mllw() &&
                    info.soundings[1] == lowestAstronomicalTide() && !info.soundings[2].known(),
                "DSPM_SDAT and M_SDAT did not give the cell's sounding datums");
        require(indices == std::vector<std::uint16_t>{1, 0, 2, 0},
                "An M_SDAT area did not override the cell's sounding datum inside it");
        require(!info.depthRaster.known() && info.areas == 2 && info.edition == "3.2 20260101",
                "A cell mixing sounding datums must not give its depth raster one datum");
    }
    {
        // An M_SDAT area repeating DSPM_SDAT changes nothing.
        Cell cell;
        cell.header(12, 16);
        const std::array<std::pair<chart::Bounds, int>, 1> same{{{{0, 0, 1, 1}, 12}}};
        cell.areas("M_SDAT", same);
        const auto info = chart::readEncSoundingDatums(*cell.dataset, "US5SAME");
        require(info.soundings == std::vector{mllw()} && info.depthRaster == mllw(),
                "A uniform cell must keep one sounding datum");
    }
    {
        // Without DSPM_SDAT, M_SDAT areas covering all of the cell's data
        // name its datum. Areas covering only part of it name theirs alone;
        // with neither, the datum is unknown and never assumed.
        const std::array<std::pair<chart::Bounds, int>, 1> areas{{{{0, 0, 1, 1}, 23}}};
        Cell cell;
        cell.header(std::nullopt, 16);
        cell.areas("M_SDAT", areas);
        cell.coverage({0, 0, 1, 1});
        const auto covered = chart::readEncSoundingDatums(*cell.dataset, "US5AREA");
        require(covered.soundings == std::vector{lowestAstronomicalTide()} &&
                    covered.depthRaster == lowestAstronomicalTide(),
                "M_SDAT areas covering the cell's data did not name its sounding datum");
        Cell partial;
        partial.header(std::nullopt, 16);
        partial.areas("M_SDAT", areas);
        partial.coverage({0, 0, 3, 1});
        const std::array positions{chart::Point{0.5, 0.5}, chart::Point{2.5, 0.5}};
        std::vector<std::uint16_t> indices;
        const auto part = chart::readEncSoundingDatums(*partial.dataset, "US5PART", positions, &indices);
        require(part.soundings.size() == 2 && !part.soundings[0].known() &&
                    part.soundings[1] == lowestAstronomicalTide() && indices == std::vector<std::uint16_t>{1, 0} &&
                    !part.depthRaster.known(),
                "An M_SDAT area's datum was given to soundings outside it");
        Cell bare;
        bare.header(std::nullopt, 16);
        const auto info = chart::readEncSoundingDatums(*bare.dataset, "US5BARE");
        require(info.soundings.size() == 1 && !info.soundings.front().known() && !info.depthRaster.known(),
                "A cell without a sounding datum must not be given one");
    }
}

} // namespace

// A registry that keeps every ENC seen must not make an unchanged view scan
// it again: only a new source or new visible tiles do. Moving within the
// same tiles reorders the sources there without publishing anything.
void testSourceScans(const std::filesystem::path& cache) {
    using Counter = chart::relief_profile::Counter;
    for (const auto tile : {chart::ReliefTile{fixtureZoom, 309, 378}, chart::ReliefTile{fixtureZoom, 310, 378}}) {
        writeReliefTile(cache, tile);
    }
    const auto west = chart::reliefTileBounds({fixtureZoom, 309, 378});
    const auto missing = cache / "no-enc";
    std::filesystem::create_directories(missing);
    const auto source = [&](std::string name, chart::Bounds bounds) {
        chart::Chart chart;
        chart.name = std::move(name);
        chart.bounds = bounds;
        chart.compilationScale = 22000;
        chart.usageBand = 5;
        // No such file: the cell is done without relief data.
        chart.encSource = chart::EncSource{missing / (chart.name + ".000"), {}};
        return chart;
    };
    const auto distant = [&](std::string name, double longitude) {
        const auto southwest = chart::mercator(longitude, 10.0), northeast = chart::mercator(longitude + 0.1, 10.1);
        return source(std::move(name), {southwest.x, southwest.y, northeast.x, northeast.y});
    };
    chart::EncReliefSources sources;
    for (int i = 0; i < 40; ++i) sources.add(distant("US5TEST" + std::to_string(i), -60.0 + i * 0.2));
    // Two sources on the visible tiles, either side of the middle of the screen.
    const auto width = west.east - west.west;
    sources.add(source("US5NEARW", {west.west, west.south, west.east - width / 4, west.north}));
    sources.add(source("US5NEARE", {west.east + width / 4, west.south, west.east + width, west.north}));
    const auto registry = sources.cells().size();
    const chart::View view{{west.east, west.center().y}, chart::worldWidth / (1 << fixtureZoom) / 512, 0, 80};

    chart::WorkerPool pool(1);
    std::counting_semaphore<1024> available{0};
    chart::ReliefLoader loader(pool, cache, true, true, 0, [&] { available.release(); });
    const auto before = counter(Counter::sourceScans);
    loader.requestViewport(view, {40, 20}, chart::Activity::idle, true, sources);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    chart::ReliefUpdate ready;
    for (;;) {
        if (auto update = loader.take()) {
            if (update->ready) {
                ready = std::move(*update);
                break;
            }
        } else if (!available.try_acquire_until(deadline)) {
            throw std::runtime_error("Relief with registry sources did not finish");
        }
    }
    require(ready.meshes.size() == 2, "The registry sources did not leave the fixture relief in place");
    for (int i = 0; i < 20; ++i) {
        auto nearby = view;
        nearby.center.x += (i % 2 ? 1 : -1) * width / 50; // Swaps the nearer source, keeps both tiles.
        require(!loader.requestViewport(nearby, {40, 20}, chart::Activity::idle, true, sources),
                "A small move changed the visible relief tiles");
        require(!loader.take(), "Reordering the same sources published an update");
    }
    require(counter(Counter::sourceScans) == before + registry, "An unchanged view scanned its registry again");
    sources.add(distant("US5TESTX", -40.0));
    loader.requestViewport(view, {40, 20}, chart::Activity::idle, true, sources);
    loader.requestViewport(view, {40, 20}, chart::Activity::idle, true, sources);
    require(counter(Counter::sourceScans) == before + 2 * registry + 1,
            "A new registry source was not scanned exactly once");
    require(!loader.take(), "A new source away from the view published an update");
    auto moved = view;
    moved.center.x += 2 * width;
    loader.requestViewport(moved, {40, 20}, chart::Activity::idle, true, sources);
    require(counter(Counter::sourceScans) == before + 3 * registry + 2, "New visible tiles did not scan the registry");
    // Without a registry generation every update scans what it was given.
    loader.requestViewport(moved, {40, 20}, chart::Activity::idle, true, sources.cells());
    loader.requestViewport(moved, {40, 20}, chart::Activity::idle, true, sources.cells());
    require(counter(Counter::sourceScans) == before + 5 * registry + 4,
            "A plain source list was not scanned on each update");
    loader.wait();
}

void testReliefLifecycle(const std::filesystem::path& cache) {
    const chart::ReliefTile tile{fixtureZoom, 309, 378};
    const auto bounds = chart::reliefTileBounds(tile);
    const chart::View view{bounds.center(), chart::worldWidth / (1 << fixtureZoom) / 512, 0, 74};
    const auto sources = cache / "sources";
    std::filesystem::create_directories(sources);
    chart::InventoryRevision revision;
    revision.identity = revision.cell.cell = "US5TEST";
    revision.cell.source = sources / "US5TEST.000";
    revision.cell.fingerprint.assign(64, 'a');
    revision.status = chart::InventoryStatus::prepared;
    revision.generationManifest = "fixture.manifest";
    chart::InventoryStore inventory(cache / "chart-inventory.sqlite");
    require(inventory.activateGeneration(revision, 0), "Publish the test ENC generation");
    const auto pin = std::make_shared<chart::DatasetGeneration>(cache,
        chart::DatasetVersionRef{revision.cell.source.string(), {}, revision.cell.fingerprint},
        std::filesystem::path{});
    const std::array cells{chart::EncReliefCell{"US5TEST", bounds, {revision.cell.source, {}}, 22000, 5, pin}};

    const auto has = [&](chart::ReliefState state) {
        const auto result = inventory.lifecycle("installed", revision.identity);
        return result.size() == 1 && std::ranges::any_of(result.front().observations, [&](const auto& item) {
            return item.configuration == "viewport" && item.state == chart::LifecycleState{state};
        });
    };
    chart::WorkerPool pool(1);
    chart::ReliefLoader loader(pool, cache, true, true, 0);
    loader.requestViewport(view, {40, 20}, chart::Activity::idle, true, cells);
    loader.wait();
    require(has(chart::ReliefState::missingSources), "A live relief loader must report unavailable ENC inputs");
    loader.requestViewport(view, {40, 20}, chart::Activity::idle, false, cells);
    loader.wait();
    require(has(chart::ReliefState::invalidated), "Retiring relief must report the exact released generation");
}

int main(int argc, char** argv) {
    std::filesystem::path cache;
    int result = 0;
    try {
        GDALAllRegister();
        if (argc == 3 && std::string_view(argv[1]) == "--write-enc-fixture") {
            writeCoastlineCell(argv[2], chart::mercator(-71.05, 42.35), chart::mercator(-71.03, 42.35));
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--write-datum-fixture") {
            writeLocalDatumGridFixture(argv[2]);
            return 0;
        }
        auto temporary = (std::filesystem::temp_directory_path() / "chart-relief-datum-test-XXXXXX").string();
        if (!mkdtemp(temporary.data())) throw std::runtime_error("Cannot create the relief datum test cache");
        cache = temporary;
        const bool benchmark = argc == 2 && std::string_view(argv[1]) == "--progressive-benchmark";
        if (argc != 1 && !benchmark) {
            throw std::invalid_argument("Usage: relief-datum-tests [--progressive-benchmark | "
                                        "--write-enc-fixture FILE.000 | --write-datum-fixture DIRECTORY]");
        }
        const std::array<std::pair<const char*, std::function<void()>>, 37> tests{{
            {"identity and sign", testIdentityAndSign},
            {"separation grids", testGridModel},
            {"offline local datum grids", [&] { testLocalDatumGrids(cache / "grids"); }},
            {"datum provider selection and persistent point transformations", [&] { testDatumProviders(cache / "point-datums"); }},
            {"VDatum lattice", testVdatumLattice},
            {"VDatum active fetch lifetime", [&] { testVdatumFetchLifetime(cache / "lattice-lifetime"); }},
            {"concurrent and multiresolution VDatum cache", [&] { testConcurrentVdatum(cache / "shared-vdatum"); }},
            {"VDatum answers, regions and records", [&] { testVdatumAnswers(cache / "vdatum"); }},
            {"constant separations", [&] { testConstantSeparations(cache); }},
            {"varying separation before fusion", [&] { testVaryingSeparationBeforeFusion(cache); }},
            {"unknown datum, missing grid, outside model", [&] { testUnavailableDatums(cache); }},
            {"observation datums", [&] { testObservationDatums(cache); }},
            {"shared tile edges", [&] { testSharedEdges(cache); }},
            {"canonical physical relief across chart datums", [&] { testCommonPhysicalFrame(cache); }},
            {"warped raster respects exact datum support", [&] { testWarpedRasterFootprints(cache); }},
            {"order independence", [&] { testOrderIndependence(cache); }},
            {"cache identity", testCacheIdentity},
            {"3DEP catalogue responses", testUsgsCatalogue},
            {"loader warm reuse and unverified ETOPO", [&] { testLoader(cache / "loader"); }},
            {"cached native relief leaves incompatible heights out", [&] { testCachedNativeRelief(cache / "native-relief"); }},
            {"pan retains visible relief while stitching", [&] { testPanKeepsStitchedRelief(cache / "pan"); }},
            {"camera changes retain visible relief until replacement", [&] { testLevelChangeKeepsRelief(cache / "level-change"); }},
            {"camera changes retain unmeshed datum protection", [&] { testLevelChangeKeepsUnmeshedDatumFill(cache / "datum-fill"); }},
            {"coastline previews retain visible terrain", [&] {
                testReliefPreviewCoverage(cache / "coastline-preview", LocalReliefPreview::coastline);
            }},
            {"partial surfaces retain visible terrain", [&] {
                testReliefPreviewCoverage(cache / "partial-preview", LocalReliefPreview::partialRaster);
            }},
            {"complete local surfaces replace visible terrain early", [&] {
                testReliefPreviewCoverage(cache / "complete-preview", LocalReliefPreview::completeRaster);
            }},
            {"resource pressure retains terrain until stationary recovery", [&] {
                testLevelPressureKeepsRelief(cache / "pressure-preview", PressureHandoff::recover);
            }},
            {"disabling relief retires a pressure fallback", [&] {
                testLevelPressureKeepsRelief(cache / "pressure-disable", PressureHandoff::disable);
            }},
            {"superseding an ENC source retires a pressure fallback", [&] {
                testLevelPressureKeepsRelief(cache / "pressure-supersede", PressureHandoff::supersede);
            }},
            {"visible stitch variants retire together", [&] { testChangedNeighborRestitchesGroup(cache / "restitch"); }},
            {"loader with VDatum on demand", [&] { testVdatumLoader(cache / "vdatum-loader"); }},
            {"preview and refinement while datum is queued separately", [&] { testProgressiveLoader(cache / "progressive"); }},
            {"stationary relief recovers as reservations are released", [&] { testReliefResourceRecovery(cache / "pressure"); }},
            {"loader retries failed raster downloads", [&] { testRasterRetry(cache / "raster-retry"); }},
            {"unchanged view skips the source registry", [&] { testSourceScans(cache / "scans"); }},
            {"S-57 sounding datums", testEncSoundingDatums},
            {"live inventory lifecycle", [&] { testReliefLifecycle(cache / "lifecycle"); }},
        }};
        if (benchmark) {
            testProgressiveLoader(cache / "progressive", true);
        } else {
            for (const auto& [name, test] : tests) {
                const auto start = std::chrono::steady_clock::now();
                test();
                const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
                std::cout << "ok " << name << " (" << static_cast<int>(elapsed.count() + 0.5) << " ms)\n";
            }
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    if (!cache.empty()) std::filesystem::remove_all(cache);
    return result;
}
