/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "relief/relief_providers.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <cpl_error.h>
#include <cpl_string.h>
#include <gdal_priv.h>
#include <gdal_utils.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::array<ReliefProviderInfo, reliefProviderCount> known{{
    {ReliefProvider::mapzen, "mapzen", "Mapzen Terrain Tiles", "AWS Open Data",
     "Web Mercator land and ocean tiles through level 14", "Mixed source references; visual preview",
     "Per-source attribution and reuse terms",
     "https://registry.opendata.aws/terrain-tiles/", 0, false, false, false},
    {ReliefProvider::etopo, "etopo", "NOAA ETOPO", "2022", "Worldwide land and ocean",
     "EGM2008", "NOAA public data; cite DOI 10.25921/fd45-gt74",
     "https://www.ncei.noaa.gov/products/etopo-global-relief-model", 463, false, false, false},
    {ReliefProvider::gebco, "gebco", "GEBCO", "2026", "Worldwide land, ice surface and ocean",
     "Nominal mean sea level; some shallow sources use other datums",
     "Public domain; attribution, GEBCO terms of use and navigation disclaimer apply",
     "https://www.gebco.net/data-products-gridded-bathymetry-data/gebco2026-grid", 463, true, false, false},
    {ReliefProvider::ausBathyTopo, "ausbathytopo", "Geoscience Australia AusBathyTopo", "2023 (DEA COG)",
     "Australian region land and ocean, including modelled and interpolated cells",
     "Approximate mean sea level; mixed-source visual preview",
     "CC BY 4.0; credit Geoscience Australia and cite DOI 10.26186/148758",
     "https://knowledge.dea.ga.gov.au/data/external-data/ga-ausbathytopo-250m/", 250, false, false, false},
    {ReliefProvider::noaaCrm, "noaa-crm", "NOAA Coastal Relief Models", "2023 and 2025",
     "Coastal model footprints in the US Northeast, California, the Pacific Northwest, Puerto Rico and Hawaii",
     "EGM2008 for mainland volumes and dataset-specific mean sea level for Hawaii and Puerto Rico",
     "NOAA public data; cite NOAA NCEI and DOI 10.25921/5ZN5-KN44",
     "https://www.ncei.noaa.gov/products/coastal-relief-model", 30, true, false, false},
    {ReliefProvider::pacificBathymetry, "dep-bathymetry", "Digital Earth Pacific satellite-derived bathymetry", "0.0.1",
     "Optically visible shallow water in published Pacific Island COG footprints", "Unspecified; visual estimates",
     "CC BY 4.0; credit Digital Earth Pacific and ESA Sentinel-2",
     "https://registry.opendata.aws/dep-satellite-derived-bathymetry/", 10, false, false, false},
    {ReliefProvider::ibcso, "ibcso", "International Bathymetric Chart of the Southern Ocean", "2025 annual release",
     "Directly observed Southern Ocean cells south of 50° S", "Nominal mean sea level; visual preview",
     "CC BY 4.0; credit the IBCSO team and Australian Antarctic Division COG distribution",
     "https://ibcso.org/ibcso-2025-annual-release/", 500, false, false, true},
    {ReliefProvider::ibcao, "ibcao", "International Bathymetric Chart of the Arctic Ocean", "5.2 (2026)",
     "Direct sounding coverage in the Arctic north of 64° N", "Nominal mean sea level; visual preview",
     "Open Data Commons Attribution License; credit IBCAO, DOI 10.17043/ibcao-5.2",
     "https://www.gebco.net/data-products/gridded-bathymetry-data/arctic-ocean", 100, false, false, true},
    {ReliefProvider::gmrt, "gmrt", "GMRT masked multibeam", "4.5.1",
     "Worldwide curated survey footprints", "Survey source reference; no common datum verified",
     "CC BY 4.0; cite GMRT and the identifiable contributing surveys",
     "https://www.gmrt.org/services/", 100, false, false, true},
    {ReliefProvider::emodnet, "emodnet", "EMODnet DTM", "2024",
     "Survey-supported pixels in Europe, adjacent seas and the Caribbean", "EMODnet DTM 2024 nominal LAT",
     "CC BY 4.0; cite EMODnet Bathymetry Consortium, DOI 10.12770/cf51df64-56f9-4a99-b1aa-36b8d7b743a1",
     "https://emodnet.ec.europa.eu/en/bathymetry", 115, false, false, true},
    {ReliefProvider::chsNonna, "chs-nonna", "Canadian Hydrographic Service NONNA", "10 m and 100 m",
     "Published Canadian hydrographic survey coverage", "Local chart datum, with legacy regional differences",
     "Open Government Licence – Canada and NONNA terms; credit Canadian Hydrographic Service",
     "https://www.charts.gc.ca/data-gestion/nonna/index-eng.html", 0, false, false, true},
    {ReliefProvider::linzCoastal, "linz-coastal", "LINZ Coastal Elevation", "National 1 m collection",
     "Published New Zealand coastal LiDAR footprints", "NZVD2016",
     "CC BY 4.0; credit Toitū Te Whenua Land Information New Zealand and collection contributors",
     "https://registry.opendata.aws/nz-coastal/", 1,
     false, false, true},
    {ReliefProvider::bluetopo, "bluetopo", "NOAA BlueTopo", "rolling",
     "Published NOAA bathymetric tile footprints", "NAVD88 where verified in source metadata",
     "CC0 1.0; credit NOAA and the original contributing surveys",
     "https://nauticalcharts.noaa.gov/data/bluetopo.html", 0, false, false, true},
    {ReliefProvider::srtm, "srtm", "NASA SRTM land DEM", "v3 (GMT archive)",
     "Published land tiles from about 56° S to 60° N", "EGM96",
     "NASA and USGS public data; credit the SRTM mission and GMT distribution",
     "https://www.generic-mapping-tools.org/remote-datasets/earth-relief.html", 0, false, true, false},
    {ReliefProvider::nasadem, "nasadem", "NASA NASADEM HGT", "v001 (OpenTopography COG)",
     "Published SRTM-derived land granules between about 56° S and 61° N", "EGM96",
     "NASA public data; credit JPL, LP DAAC and OpenTopography; cite DOI 10.5069/G93T9FD9",
     "https://portal.opentopography.org/datasetMetadata?otCollectionID=OT.032021.4326.2", 30, false, true, false},
    {ReliefProvider::copernicus90, "copernicus-90", "Copernicus GLO-90", "2021 (AWS COG)",
     "Worldwide land granules in the published inventory", "EGM2008",
     "Copernicus DEM licence; modified-product source notice required",
     "https://registry.opendata.aws/copernicus-dem/", 90, true, true, false},
    {ReliefProvider::aw3d30, "aw3d30", "JAXA ALOS AW3D30", "v3.2 (JAXA Earth COG)",
     "Published near-global land surface-model granules", "EGM96",
     "JAXA terms require attribution and advance notice for commercial use",
     "https://eolp.jaxa.jp/research/ALOS_Global_DSM_dataset.html", 30, false, true, false},
    {ReliefProvider::copernicus30, "copernicus-30", "Copernicus GLO-30 Public", "2021 (AWS COG)",
     "Public worldwide land granules; some granules are withheld", "EGM2008",
     "Copernicus DEM licence; modified-product source notice required",
     "https://registry.opendata.aws/copernicus-dem/", 30, true, true, false},
    {ReliefProvider::usgs, "3dep", "USGS 3DEP", "rolling", "Published United States elevation mosaic",
     "Per-mosaic catalogue metadata", "USGS public data; acknowledge USGS and source contributors",
     "https://www.usgs.gov/3d-elevation-program", 0, false, true, false},
}};

constexpr auto providerIndex(ReliefProvider provider) { return static_cast<std::size_t>(provider); }

static_assert([] {
    for (std::size_t index = 0; index < known.size(); ++index) {
        if (providerIndex(known[index].id) != index) return false;
    }
    return true;
}(), "Relief provider records must match the enum order");

bool cropValid(Bounds bounds) {
    return std::isfinite(bounds.west) && std::isfinite(bounds.south) &&
           std::isfinite(bounds.east) && std::isfinite(bounds.north) &&
           bounds.west >= -180.0 && bounds.east <= 180.0 && bounds.south >= -90.0 && bounds.north <= 90.0 &&
           bounds.west < bounds.east && bounds.south < bounds.north;
}

std::size_t cellIndex(int lon, int lat) {
    return static_cast<std::size_t>((lat + 90) * 360 + lon + 180);
}

std::string copernicusHost(ReliefProvider provider) {
    const auto spacing = provider == ReliefProvider::copernicus30 ? "30m" : "90m";
    return std::string("https://copernicus-dem-") + spacing + ".s3.amazonaws.com/";
}

std::string granuleName(ReliefProvider provider, int lon, int lat) {
    std::array<char, 64> name{};
    std::snprintf(name.data(), name.size(), "Copernicus_DSM_COG_%s_%c%02d_00_%c%03d_00_DEM",
                  provider == ReliefProvider::copernicus30 ? "10" : "30",
                  lat < 0 ? 'S' : 'N', std::abs(lat), lon < 0 ? 'W' : 'E', std::abs(lon));
    return name.data();
}

bool parseInventory(std::istream& input, std::array<bool, 180 * 360>& result, ReliefProvider provider,
                    std::stop_token stop) {
    std::array<bool, 180 * 360> found{};
    std::string line;
    std::size_t count{};
    const auto prefix = provider == ReliefProvider::copernicus30 ? "Copernicus_DSM_COG_10_" :
                                                                 "Copernicus_DSM_COG_30_";
    while (std::getline(input, line)) {
        if (stop.stop_requested()) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() != 40 || !line.starts_with(prefix)) return false;
        int lat{}, lon{};
        char ns{}, ew{};
        if (std::sscanf(line.c_str() + 22, "%c%2d_00_%c%3d_00_DEM", &ns, &lat, &ew, &lon) != 4) return false;
        if ((ns != 'N' && ns != 'S') || (ew != 'E' && ew != 'W')) return false;
        if (ns == 'S') lat = -lat;
        if (ew == 'W') lon = -lon;
        if (lat < -90 || lat >= 90 || lon < -180 || lon >= 180 || granuleName(provider, lon, lat) != line) return false;
        auto& cell = found[cellIndex(lon, lat)];
        if (!cell) ++count;
        cell = true;
    }
    if (!input.eof() || count < 1000) return false;
    result = found;
    return true;
}

struct DatasetCloser {
    void operator()(GDALDataset* dataset) const { GDALClose(dataset); }
};

class ThreadConfig {
public:
    ThreadConfig(const char* key, const char* value) : key_(key) {
        if (const auto* old = CPLGetThreadLocalConfigOption(key, nullptr)) previous_ = old;
        CPLSetThreadLocalConfigOption(key, value);
    }
    ~ThreadConfig() { CPLSetThreadLocalConfigOption(key_, previous_ ? previous_->c_str() : nullptr); }
    ThreadConfig(const ThreadConfig&) = delete;
    ThreadConfig& operator=(const ThreadConfig&) = delete;

private:
    const char* key_;
    std::optional<std::string> previous_;
};

} // namespace

std::span<const ReliefProviderInfo, reliefProviderCount> reliefProviders() { return known; }

const ReliefProviderInfo& reliefProviderInfo(ReliefProvider provider) { return known.at(providerIndex(provider)); }

std::optional<ReliefProvider> findReliefProvider(std::string_view key) {
    const auto found = std::ranges::find(known, key, &ReliefProviderInfo::key);
    return found == known.end() ? std::nullopt : std::optional{found->id};
}

ReliefProviderSelection defaultReliefProviders() {
    ReliefProviderSelection selection{};
    for (const auto& info : known) selection[providerIndex(info.id)] = info.defaultEnabled;
    return selection;
}

ReliefProviderSelection parseReliefProviders(std::string_view keys) {
    ReliefProviderSelection selection{};
    if (keys == "none") return selection;
    do {
        const auto comma = keys.find(',');
        auto key = keys.substr(0, comma);
        const auto first = key.find_first_not_of(" \t");
        if (first == std::string_view::npos) throw std::invalid_argument("Empty relief provider identifier");
        key = key.substr(first, key.find_last_not_of(" \t") - first + 1);
        if (key == "copernicus") {
            selection[providerIndex(ReliefProvider::copernicus30)] = true;
            selection[providerIndex(ReliefProvider::copernicus90)] = true;
        } else if (const auto provider = findReliefProvider(key)) {
            selection[providerIndex(*provider)] = true;
        } else {
            throw std::invalid_argument("Unknown relief provider: " + std::string(key));
        }
        if (comma == std::string_view::npos) break;
        keys.remove_prefix(comma + 1);
    } while (true);
    return selection;
}

std::string_view reliefProviderCacheKey(ReliefProvider provider) {
    switch (provider) {
        case ReliefProvider::mapzen: return "mapzen-geotiff-v1";
        case ReliefProvider::gebco: return "gebco-2026";
        case ReliefProvider::ausBathyTopo: return "ausbathytopo-2023-dea";
        case ReliefProvider::noaaCrm: return "noaa-crm-2023-2025";
        case ReliefProvider::pacificBathymetry: return "dep-sdb-0.0.1";
        case ReliefProvider::ibcso: return "ibcso-annual-2025-survey";
        case ReliefProvider::ibcao: return "ibcao-5.2-survey";
        case ReliefProvider::gmrt: return "gmrt-survey";
        case ReliefProvider::bluetopo: return "bluetopo-survey-v1";
        case ReliefProvider::emodnet: return "emodnet-2024-survey";
        case ReliefProvider::chsNonna: return "chs-nonna-wcs-v1";
        case ReliefProvider::linzCoastal: return "linz-coastal-nzvd2016-v1";
        case ReliefProvider::srtm: return "srtm-v3-gmt";
        case ReliefProvider::nasadem: return "nasadem-v001-opentopography";
        case ReliefProvider::aw3d30: return "jaxa-aw3d30-v3.2";
        case ReliefProvider::copernicus30: return "copernicus-30-2021";
        case ReliefProvider::copernicus90: return "copernicus-90-2021";
        default: return reliefProviderInfo(provider).key;
    }
}

CopernicusRelief::Coverage& CopernicusRelief::coverage(ReliefProvider provider) {
    return provider == ReliefProvider::copernicus30 ? glo30_ : glo90_;
}

bool CopernicusRelief::loadCoverage(ReliefProvider provider, const fs::path& cache, const fs::path& stage, const ReliefFetch& transport, std::stop_token stop) {
    auto& index = coverage(provider);
    if (index.loaded) return true;
    const auto path = cache / "relief-v1" / "provider-index" /
        (std::string(reliefProviderCacheKey(provider)) + "-tiles.txt");
    constexpr std::size_t inventoryLimit = 3U << 20;
    const auto load = [&](const fs::path& file) {
        std::error_code error;
        const auto size = fs::file_size(file, error);
        if (error || size > inventoryLimit) return false;
        std::ifstream input(file);
        return input && parseInventory(input, index.cells, provider, stop);
    };
    // The first of several pack workers downloads the inventory for all.
    static std::mutex publishing;
    const std::lock_guard lock(publishing);
    if (load(path)) return index.loaded = true;
    if (stop.stop_requested()) return false;
    // The raw crop is already in a unique staging directory. Keep the
    // inventory download there until a validated index can be published.
    const auto pending = stage / path.filename();
    transport(copernicusHost(provider) + "tileList.txt", pending, stop);
    if (stop.stop_requested()) return false;
    if (!load(pending)) throw std::runtime_error("Invalid Copernicus tile inventory");
    fs::create_directories(path.parent_path());
    fs::rename(pending, path);
    return index.loaded = true;
}

bool CopernicusRelief::writeCrop(ReliefProvider provider, Bounds geographic,
                               const fs::path& cache, const fs::path& destination,
                               const ReliefFetch& transport, std::stop_token stop) {
    if ((provider != ReliefProvider::copernicus30 && provider != ReliefProvider::copernicus90) ||
        !cropValid(geographic) || geographic.east - geographic.west > 2 || geographic.north - geographic.south > 2) {
        throw std::invalid_argument("Invalid Copernicus DEM crop");
    }
    if (!loadCoverage(provider, cache, destination.parent_path(), transport, stop)) return false;
    registerGdalDrivers();
    const ThreadConfig timeout("GDAL_HTTP_TIMEOUT", "12");
    const ThreadConfig connect("GDAL_HTTP_CONNECTTIMEOUT", "4");
    const ThreadConfig directory("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
    // A pack needs every crop. The viewer asks again later instead.
    std::optional<ThreadConfig> retries, delay;
    if (keepOpen_) {
        retries.emplace("GDAL_HTTP_MAX_RETRY", "4");
        delay.emplace("GDAL_HTTP_RETRY_DELAY", "1");
    }
    const auto& inventory = coverage(provider).cells;
    std::vector<std::pair<int, int>> granules;
    for (int lat = static_cast<int>(std::floor(geographic.south)); lat < std::ceil(geographic.north); ++lat) {
        for (int lon = static_cast<int>(std::floor(geographic.west)); lon < std::ceil(geographic.east); ++lon) {
            if (stop.stop_requested()) return false;
            const auto cell = cellIndex(lon, lat);
            if (!inventory[cell]) continue;
            granules.emplace_back(lon, lat);
        }
    }
    if (granules.empty()) return false;
    using Dataset = std::unique_ptr<GDALDataset, DatasetCloser>;
    // A pack worker writes neighboring crops in turn. Keeping a few adjacent
    // COGs open lets GDAL reuse decoded blocks and range reads.
    std::vector<std::shared_ptr<GDALDataset>> datasets;
    for (const auto& [lon, lat] : granules) {
        if (stop.stop_requested()) return false;
        const auto name = granuleName(provider, lon, lat);
        const auto hit = std::find_if(recent_.begin(), recent_.end(),
            [&](const auto& entry) { return entry.first == name; });
        if (hit != recent_.end()) {
            datasets.push_back(hit->second);
            std::rotate(hit, hit+1, recent_.end());
            continue;
        }
        const auto url = "/vsicurl/" + copernicusHost(provider) + name + '/' + name + ".tif";
        constexpr std::array drivers{"GTiff", static_cast<const char*>(nullptr)};
        Dataset input(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(url).c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
                                                          drivers.data(), nullptr, nullptr)));
        if (stop.stop_requested()) return false;
        if (!input || input->GetRasterCount() != 1 || !input->GetSpatialRef()) {
            throw std::runtime_error("Cannot open published Copernicus DEM tile " + name);
        }
        datasets.emplace_back(std::move(input));
        if (keepOpen_) {
            if (recent_.size() == 16) recent_.erase(recent_.begin());
            recent_.emplace_back(name, datasets.back());
        }
    }
    std::vector<GDALDatasetH> sources;
    for (const auto& input : datasets) sources.push_back(input.get());

    // Bound the decoded crop before GDAL allocates warp buffers. The native
    // sampling cap avoids inventing detail when zoomed beyond the public DSM.
    constexpr double rad = 3.14159265358979323846 / 180;
    const auto samplesPerDegree = provider == ReliefProvider::copernicus30 ? 3600.0 : 1200.0;
    const auto dimension = [](double samples) { return std::clamp(static_cast<int>(std::ceil(samples)), 1, 256); };
    const auto width = dimension((geographic.east - geographic.west) * samplesPerDegree *
                                 std::max(0.1, std::cos(geographic.center().y * rad)));
    const auto height = dimension((geographic.north - geographic.south) * samplesPerDegree);
    CPLStringList arguments;
    for (const auto* arg : {"-of", "GTiff", "-t_srs", "EPSG:4326", "-novshift", "-r", "bilinear",
                            "-ot", "Float32", "-dstnodata", "nan", "-wm", "4", "-co", "COMPRESS=DEFLATE",
                            "-co", "PREDICTOR=3", "-te"}) arguments.AddString(arg);
    for (const auto coordinate : {geographic.west, geographic.south, geographic.east, geographic.north}) {
        // World tiles at the deepest zoom are still substantially wider than
        // this precision, and repeated requests write the same crop extent.
        arguments.AddString(std::to_string(coordinate).c_str());
    }
    arguments.AddString("-ts");
    arguments.AddString(std::to_string(width).c_str());
    arguments.AddString(std::to_string(height).c_str());
    const std::unique_ptr<GDALWarpAppOptions, decltype(&GDALWarpAppOptionsFree)> options(
        GDALWarpAppOptionsNew(arguments.List(), nullptr), &GDALWarpAppOptionsFree);
    if (!options) throw std::runtime_error("Cannot configure Copernicus crop");
    GDALWarpAppOptionsSetProgress(options.get(), [](double, const char*, void* token) {
        return static_cast<int>(!static_cast<const std::stop_token*>(token)->stop_requested());
    }, &stop);
    int invalid{};
    CPLErrorReset();
    Dataset result(static_cast<GDALDataset*>(GDALWarp(chart::platform::narrow(destination).c_str(), nullptr,
        static_cast<int>(sources.size()), sources.data(), options.get(), &invalid)));
    if (stop.stop_requested()) return false;
    if (!result || invalid || CPLGetLastErrorType() >= CE_Failure) {
        recent_.clear();
        throw std::runtime_error("Cannot normalize Copernicus DEM crop");
    }
    result.reset();
    if (CPLGetLastErrorType() >= CE_Failure) throw std::runtime_error("Cannot store Copernicus DEM crop");
    return true;
}

} // namespace chart
