/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Offline vertical datum tests for chart depths and terrain providers.

#include "relief/enc_relief.hpp"
#include "relief/relief_loader.hpp"
#include "relief/relief_profile.hpp"
#include "relief/vdatum.hpp"
#include "relief/vertical_datum.hpp"
#include "relief_fixtures.hpp"
#include "scheduler/resource_manager.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cmath>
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
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace relief_fixtures;
using chart::VerticalDatum;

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

void testCommonPhysicalFrame() {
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
        if (argc != 1) {
            throw std::invalid_argument("Usage: relief-datum-tests [--write-enc-fixture FILE.000 | "
                                        "--write-datum-fixture DIRECTORY]");
        }
        auto temporary = (std::filesystem::temp_directory_path() / "chart-relief-datum-test-XXXXXX").string();
        if (!mkdtemp(temporary.data())) throw std::runtime_error("Cannot create the relief datum test cache");
        cache = temporary;
        const std::array<std::pair<const char*, std::function<void()>>, 11> tests{{
            {"identity and sign", testIdentityAndSign},
            {"separation grids", testGridModel},
            {"offline local datum grids", [&] { testLocalDatumGrids(cache / "grids"); }},
            {"datum provider selection and persistent point transformations", [&] { testDatumProviders(cache / "point-datums"); }},
            {"VDatum lattice", testVdatumLattice},
            {"VDatum active fetch lifetime", [&] { testVdatumFetchLifetime(cache / "lattice-lifetime"); }},
            {"concurrent and multiresolution VDatum cache", [&] { testConcurrentVdatum(cache / "shared-vdatum"); }},
            {"VDatum answers, regions and records", [&] { testVdatumAnswers(cache / "vdatum"); }},
            {"canonical physical frame across chart datums", testCommonPhysicalFrame},
            {"3DEP catalogue responses", testUsgsCatalogue},
            {"S-57 sounding datums", testEncSoundingDatums},
        }};
        for (const auto& [name, test] : tests) {
            try {
                test();
            } catch (const std::exception& error) {
                throw std::runtime_error(std::string(name) + ": " + error.what());
            }
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    if (!cache.empty()) std::filesystem::remove_all(cache);
    return result;
}
