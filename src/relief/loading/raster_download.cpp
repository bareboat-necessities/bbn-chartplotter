/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/loading/detail.hpp"
#include "downloader/pack_retry.hpp"
#include "relief/loading/pack_gebco.hpp"

namespace chart {

namespace relief_loader_detail {

std::string etopoQuery(Bounds bounds) {
    // ETOPO's axes start half a 15 arc-second sample inside -90° and 0°.
    // Select absolute integer indices and a globally aligned stride so
    // sampling agrees across overlapping crops.
    constexpr int samplesPerDegree = 240;
    const int stride = std::max(1, static_cast<int>(std::ceil(
        std::max(bounds.east - bounds.west, bounds.north - bounds.south) * samplesPerDegree / 192)));
    const auto indices = [&](double lo, double hi, int offset, int range) {
        const int last = range * samplesPerDegree - 1;
        const double firstPixel = (lo + offset) * samplesPerDegree - 0.5;
        const double lastPixel = (hi + offset) * samplesPerDegree - 0.5;
        const int first = std::max(0, (static_cast<int>(std::floor(firstPixel / stride)) - 1) * stride);
        const int end = std::min(last, (static_cast<int>(std::ceil(lastPixel / stride)) + 1) * stride);
        return "%5B" + std::to_string(first) + ":" + std::to_string(stride) + ":" +
               std::to_string(end) + "%5D";
    };
    // XYZ tiles at zoom one and above have an edge at the Greenwich seam.
    // Keep the padded crop on the tile's longitude axis near that edge.
    const bool west = bounds.center().x < 0;
    const double lonWest = west ? bounds.west + 360 : std::max(0.0, bounds.west);
    const double lonEast = west ? std::min(0.0, bounds.east) + 360 : bounds.east;
    return "https://oceanwatch.pifsc.noaa.gov/erddap/griddap/ETOPO_2022_v1_15s.nc?z" +
           indices(bounds.south, bounds.north, 90, 180) + indices(lonWest, lonEast, 0, 360);
}

std::string usgsQuery(Bounds bounds) {
    return "https://elevation.nationalmap.gov/arcgis/rest/services/3DEPElevation/ImageServer/exportImage?bbox=" +
        std::to_string(bounds.west) + "%2C" + std::to_string(bounds.south) + "%2C" +
        std::to_string(bounds.east) + "%2C" + std::to_string(bounds.north) +
        "&bboxSR=3857&imageSR=3857&size=300%2C300&format=tiff&pixelType=F32&noData=-9999"
        "&interpolation=RSP_BilinearInterpolation&adjustAspectRatio=false&f=image";
}

std::string usgsDatumQuery(Bounds bounds) {
    // The datums of every 3DEP DEM in the mosaic the raster request draws from.
    return "https://elevation.nationalmap.gov/arcgis/rest/services/3DEPElevation/ImageServer/query?where=Category%3D1"
        "&geometry=" + std::to_string(bounds.west) + "%2C" + std::to_string(bounds.south) + "%2C" +
        std::to_string(bounds.east) + "%2C" + std::to_string(bounds.north) +
        "&geometryType=esriGeometryEnvelope&inSR=3857&spatialRel=esriSpatialRelIntersects&outFields=VerticalDatum"
        "&returnDistinctValues=true&returnGeometry=false&f=json";
}

fs::path datumSidecar(const fs::path& raster) {
    auto path = raster;
    path += ".vdatum";
    return path;
}

std::string fileText(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::array<char, maxUsgsDatumBytes + 1> text;
    input.read(text.data(), text.size());
    if (!input.eof() || input.bad()) return {};
    return {text.data(), static_cast<std::size_t>(input.gcount())};
}

std::optional<VerticalDatum> cachedUsgsDatum(const fs::path& raster) {
    const auto sidecar = datumSidecar(raster);
    std::error_code error;
    if (!fs::is_regular_file(sidecar, error)) return {};
    return usgsCatalogueDatum(fileText(sidecar));
}

StagingDirectory::StagingDirectory(const fs::path& parent) {
    fs::create_directories(parent);
    auto pattern = (parent / ".dem-download-XXXXXX").string();
    if (!chart::platform::mkdtemp(pattern.data())) {
        throw std::system_error(errno, std::generic_category(), "Create relief download staging directory");
    }
    path = pattern;
}

Bounds requestBounds(ReliefTile tile, int halo) {
    auto bounds = reliefTileBounds(tile);
    const double pad = (bounds.east - bounds.west) / rasterRequestIntervals(tile) * halo;
    return {bounds.west - pad, bounds.south - pad, bounds.east + pad, bounds.north + pad};
}

std::optional<VerticalDatum> fetchUsgsDatums(const fs::path& raster, ReliefTile tile,
                                           const ReliefDownload& download, std::stop_token stop) {
    if (auto datum = cachedUsgsDatum(raster)) return datum;
    const auto sidecar = datumSidecar(raster);
    const StagingDirectory staging(raster.parent_path());
    const auto pending = staging.path / sidecar.filename();
    download(usgsDatumQuery(requestBounds(tile)), pending, stop);
    if (stop.stop_requested()) return {};
    // Keep only an answer. A service error or an empty catalogue stays
    // unrecorded: the raster is left out for now, and the next load asks again.
    auto datum = usgsCatalogueDatum(fileText(pending));
    if (datum) fs::rename(pending, sidecar);
    return datum;
}

Bounds geographicRequest(Bounds bounds) {
    return geographic({std::max(-worldWidth * 0.5, bounds.west),
                       std::max(-worldWidth * 0.5, bounds.south),
                       std::min(worldWidth * 0.5, bounds.east),
                       std::min(worldWidth * 0.5, bounds.north)});
}

GebcoWindow gebcoWindow(Bounds bounds) {
    constexpr double samplesPerDegree = 240;
    const auto stride = std::max(1u, static_cast<unsigned>(std::ceil(
        std::max(bounds.east - bounds.west, bounds.north - bounds.south) * samplesPerDegree / 192)));
    // The service strides from the subset's first sample; choose a shared
    // global lattice so neighboring coarse queries contain matching values.
    const auto align = [stride](double degree, int origin, bool upper) {
        const double index = (degree - origin) * samplesPerDegree - 0.5;
        const double steps = upper ? std::ceil(index / stride) : std::floor(index / stride);
        return origin + (steps * stride + 0.5) / samplesPerDegree;
    };
    const Bounds aligned{std::max(-180.0, align(bounds.west, -180, false)),
                         std::max(-90.0, align(bounds.south, -90, false)),
                         std::min(180.0, align(bounds.east, -180, true)),
                         std::min(90.0, align(bounds.north, -90, true))};
    return {aligned,stride};
}

std::string gebcoQuery(Bounds bounds, bool typeIdentifiers) {
    return gebcoWindow(bounds).url(typeIdentifiers);
}

std::optional<GebcoTypeIdentifiers> fetchGebcoTypes(const fs::path& elevation, std::string_view heightIdentity,
    ReliefTile tile, const ReliefDownload& download, RawGridChecks& checks, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    if (auto cached = checks.gebcoTypes(elevation, heightIdentity, stop)) return cached;
    const auto output = gebcoTypeIdentifierPath(elevation);
    const StagingDirectory staging(output.parent_path());
    const auto pending = staging.path / output.filename();
    reliefTransport(download)(gebcoQuery(geographicRequest(requestBounds(tile)), true), pending, stop);
    if (stop.stop_requested() || !validGebcoTypeIdentifiers(elevation, pending, stop)) return {};
    if (stop.stop_requested()) return {};
    fs::rename(pending, output);
    return checks.gebcoTypes(elevation, heightIdentity, stop);
}

std::string gmrtQuery(Bounds bounds, ReliefTile tile) {
    const auto scene = reliefTileBounds(tile);
    const double metres = (scene.east - scene.west) * std::cos(bounds.center().y * radians);
    const auto resolution = std::max(120u, static_cast<unsigned>(std::ceil(metres / 192)));
    return "https://www.gmrt.org/services/GridServer?layer=topo-mask&format=geotiff&mresolution=" +
        std::to_string(resolution) + "&west=" + std::to_string(bounds.west) + "&south=" +
        std::to_string(bounds.south) + "&east=" + std::to_string(bounds.east) + "&north=" + std::to_string(bounds.north);
}

std::size_t transferMemory(Source source) {
    switch (source) {
    case Source::srtm:
    case Source::nasadem: return 32U << 20;
    case Source::mapzen:
    case Source::ausBathyTopo:
    case Source::noaaCrm:
    case Source::pacificBathymetry:
    case Source::ibcao:
    case Source::ibcso:
    case Source::aw3d30:
    case Source::bluetopo:
    case Source::emodnet:
    case Source::chsNonna:
    case Source::linzCoastal:
    case Source::copernicus30:
    case Source::copernicus90: return 8U << 20;
    default: return 256U << 10;
    }
}

RawRaster completeCachedGlo30(const fs::path& cache, Source source, ReliefTile tile, RawGridChecks& checks,
                            const ReliefProviderSelection& enabled, std::stop_token stop) {
    if (source != Source::copernicus90 || tile.zoom < minimumSourceZoom(Source::copernicus30) ||
        !enabled[sourceIndex(Source::copernicus30)]) return {};
    auto finer = cachedRaw(cache, Source::copernicus30, tile, checks, stop);
    // Published crops use identical request bounds. A dense certificate
    // guarantees this crop has no gaps for the coarser DEM to fill.
    if (!finer || finer.grid.metadata.empty || finer.grid.metadata.coverage == ReliefRasterCoverage::unchecked) return {};
    finer.substitutedGlo30 = true;
    return finer;
}

RawRaster fetchRaw(const fs::path& cache, Source source, ReliefTile tile, const ReliefDownload& download,
                   RawGridChecks& checks, CopernicusRelief* copernicus, ReliefProviderSelection enabled,
                   std::stop_token stop, const fs::path& crmDirectory) {
    const GdalCancellationScope cancellation(stop);
    if (auto existing = cachedRaw(cache, source, tile, checks, stop)) return existing;
    if (auto finer = completeCachedGlo30(cache, source, tile, checks, enabled, stop); finer) return finer;
    const bool netcdf = globalSource(source);
    const auto output = rawPath(cache, source, tile, netcdf ? ".nc" : ".tif");
    const auto bounds = requestBounds(tile);
    const auto geographicBounds = geographicRequest(bounds);
    const StagingDirectory staging(output.parent_path());
    const auto pending = staging.path / output.filename();
    if (stop.stop_requested()) return {};
    const auto& transport = reliefTransport(download);
    const auto customTile = download ? AuxiliaryReliefFetch([&](std::string_view url, const fs::path& path,
                                                               std::stop_token token) {
        download(url, path, token);
        if (token.stop_requested()) return false;
        std::error_code error;
        const auto bytes = fs::file_size(path, error);
        return !error && bytes != 0;
    }) : AuxiliaryReliefFetch{};
    switch (source) {
    case Source::mapzen:
        if (!downloadMapzenRelief(geographicBounds, tile.zoom, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::srtm:
        if (!downloadSrtmRelief(geographicBounds, tile.zoom, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::nasadem:
        if (!downloadNasademRelief(geographicBounds, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::aw3d30:
        if (!downloadAw3d30Relief(geographicBounds, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::etopo: transport(etopoQuery(geographicBounds), pending, stop); break;
    case Source::gebco: transport(gebcoQuery(geographicBounds), pending, stop); break;
    case Source::gmrt: transport(gmrtQuery(geographicBounds, tile), pending, stop); break;
    case Source::usgs: transport(usgsQuery(bounds), pending, stop); break;
    case Source::bluetopo:
        if (!downloadBlueTopoRelief(cache, geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::emodnet:
        if (!downloadEmodnetRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::chsNonna:
        if (!downloadChsNonnaRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::ausBathyTopo:
        if (!downloadAusBathyTopoRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::noaaCrm:
        if (!(crmDirectory.empty() ? downloadNoaaCrmRelief(geographicBounds, pending, stop)
                                   : noaa_crm_detail::packCrop(geographicBounds, pending, stop, crmDirectory))) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::pacificBathymetry:
        if (!downloadPacificBathymetry(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::ibcso:
        if (!downloadIbcsoRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::ibcao:
        if (!downloadIbcaoRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::linzCoastal:
        if (!downloadLinzCoastalRelief(cache, geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::copernicus30:
    case Source::copernicus90:
        if (!copernicus->writeCrop(source, geographicBounds, cache, pending, transport, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    default: throw std::invalid_argument("Unknown relief source");
    }
    if (stop.stop_requested()) return {};
    const auto verified = checks.inspect(pending, source, netcdf, {}, stop);
    if (!verified) {
        if (stop.stop_requested()) return {};
        throw std::runtime_error("Relief server returned an incomplete or unreadable elevation raster");
    }
    if (verified->metadata.empty) return rememberNoCoverage(cache, source, tile, stop);
    fs::rename(pending, output);
    if (const auto published = checks.renamed(output, *verified, netcdf, rawGridMemo(cache, source, tile, netcdf))) {
        return {output, *published};
    }
    if (auto replaced = cachedRaw(cache, source, tile, checks, stop)) return replaced;
    if (stop.stop_requested()) return {};
    throw std::runtime_error("The relief raster changed while entering the cache");
}

std::optional<ReliefRaster> describeReliefRaster(Source source, RawRaster raw, RawGridChecks& checks,
                                                 std::stop_token token, std::optional<VerticalDatum> usgsDatum) {
    if (!raw.hasElevation() || token.stop_requested()) return {};
    const auto& provider = reliefProviderInfo(source);
    // The identity must name the raster that was verified, so check that it
    // is unchanged before and after hashing.
    const bool netcdf = raw.path.extension() == ".nc";
    const auto verified = [&] {
        chart::platform::FileInfo info {};
        const auto& expected = raw.grid.info;
        return chart::platform::lstat(raw.path, &info) == 0 && info.st_dev == expected.st_dev &&
               info.st_ino == expected.st_ino && info.st_size == expected.st_size &&
               info.st_mtim.tv_sec == expected.st_mtim.tv_sec && info.st_mtim.tv_nsec == expected.st_mtim.tv_nsec &&
               relief_detail::rasterSidecarIdentity(raw.path, netcdf) == raw.grid.sidecars;
    };
    if (!verified()) return {};
    auto identity = relief_detail::rasterIdentity(raw.path, netcdf, token);
    if (identity.empty() || !verified()) return {};
    VerticalDatum datum;
    if (source == Source::etopo) {
        datum = raw.grid.metadata.datum == GridDatum::egm2008 ? VerticalDatum::egm2008() :
            VerticalDatum::unknown("ETOPO without EGM2008 metadata");
    } else if (source == Source::usgs) {
        datum = usgsDatum.value_or(VerticalDatum::unknown("3DEP vertical datum not verified"));
    }
    if (source == Source::copernicus30 || source == Source::copernicus90) datum = VerticalDatum::egm2008();
    if (source == Source::bluetopo) datum = VerticalDatum::navd88();
    if (source == Source::srtm || source == Source::nasadem || source == Source::aw3d30) {
        datum = VerticalDatum::egm96();
    }
    if (source == Source::mapzen) datum = VerticalDatum::unknown("Mapzen mixed terrain references");
    if (source == Source::gebco) datum = VerticalDatum::regional("GEBCO:2026_NOMINAL_MSL");
    if (source == Source::ausBathyTopo) datum = VerticalDatum::regional("AUSBATHYTOPO:2023_NOMINAL_MSL");
    if (source == Source::noaaCrm) {
        switch (raw.grid.metadata.datum) {
            case GridDatum::egm2008: datum = VerticalDatum::egm2008(); break;
            case GridDatum::hawaiiMsl: datum = VerticalDatum::regional("NOAA:CRM:HAWAII_MSL"); break;
            case GridDatum::puertoRicoMsl: datum = VerticalDatum::regional("NOAA:CRM:PUERTO_RICO_MSL"); break;
            case GridDatum::unknown: return {};
        }
    }
    if (source == Source::pacificBathymetry) datum = VerticalDatum::unknown("Digital Earth Pacific optical depth");
    if (source == Source::ibcso) datum = VerticalDatum::regional("IBCSO:2025:NOMINAL_MSL");
    if (source == Source::ibcao) datum = VerticalDatum::regional("IBCAO:5.2:NOMINAL_MSL");
    if (source == Source::gmrt) datum = VerticalDatum::unknown("GMRT survey datum not verified");
    if (source == Source::emodnet) datum = VerticalDatum::regional("EMODNET:DTM2024_LAT");
    if (source == Source::chsNonna) datum = VerticalDatum::unknown("CHS NONNA local chart datum");
    if (source == Source::linzCoastal) datum = VerticalDatum::regional("LINZ:NZVD2016");
    const auto name = source == Source::etopo ? std::string{"ETOPO 2022"} :
        globalSource(source) ? std::string(provider.name) + ' ' + std::string(provider.version) :
        std::string(provider.name);
    auto preview = ReliefNativePreview::none;
    switch (source) {
        case Source::gebco:
        case Source::ausBathyTopo:
        case Source::noaaCrm:
        case Source::mapzen: preview = ReliefNativePreview::combined; break;
        case Source::pacificBathymetry: preview = ReliefNativePreview::estimatedCoastalWater; break;
        case Source::gmrt:
        case Source::ibcso:
        case Source::ibcao:
        case Source::emodnet: preview = ReliefNativePreview::surveyedWater; break;
        case Source::chsNonna:
        case Source::linzCoastal: preview = ReliefNativePreview::surveyedCoastalWater; break;
        default: break;
    }
    auto types = source == Source::gebco ? checks.gebcoTypes(raw.path, identity, token) : std::nullopt;
    return ReliefRaster{std::move(raw.path), provider.landOnly,
                        provider.landOnly ? ReliefRasterKind::landDem : ReliefRasterKind::regional,
                        std::move(datum), name, std::move(identity), {}, raw.grid.metadata.coverage,
                        preview, std::move(types)};
}

namespace {

// Neighboring crops from the same few source tiles, for one worker. It writes
// the finer crops first, since a complete one also answers the coarser request.
struct CopernicusBlock {
    std::vector<ReliefTile> glo30, glo90;
};

std::vector<CopernicusBlock> copernicusBlocks(const ReliefRequests& requests) {
    std::map<std::tuple<int, int, int>, CopernicusBlock> blocks;
    const auto collect = [&](Source source, std::vector<ReliefTile> CopernicusBlock::*list) {
        for (const auto tile : requests.tiles[sourceIndex(source)]) {
            // About 2.8 degrees wide at every zoom.
            const auto side = 1 << std::clamp(tile.zoom - 7, 0, 5);
            (blocks[{tile.zoom, tile.x / side, tile.y / side}].*list).push_back(tile);
        }
    };
    collect(Source::copernicus30, &CopernicusBlock::glo30);
    collect(Source::copernicus90, &CopernicusBlock::glo90);
    std::vector<CopernicusBlock> result;
    result.reserve(blocks.size());
    for (auto& [key, block] : blocks) result.push_back(std::move(block));
    return result;
}

// Each crop takes several round trips and little processor time.
unsigned packCopernicusWorkers() {
    return std::clamp(4 * std::thread::hardware_concurrency(), 8U, 32U);
}

} // namespace

void downloadReliefRequests(const ReliefRequests& requests, const fs::path& cache, bool offline,
                            const ResourceManager* resources, const ReliefDownloadProgress& progress,
                            std::stop_token stop, const ReliefDownload& download, const ReliefDownload& metadata,
                            ReliefProviderSelection providers, bool packExport) {
    if (stop.stop_requested()) throw std::runtime_error("Relief download canceled");
    std::size_t total{};
    std::string capped;
    for (const auto source : sources) {
        const auto index = sourceIndex(source);
        total += requests.tiles[index].size();
        if (requests.capped[index]) {
            if (!capped.empty()) capped += ", ";
            capped += sourceName(source);
        }
    }
    if (!capped.empty()) {
        const auto message = "Relief request exceeds the tile limit for " + capped + ". Select a smaller area.";
        if (total == 0) throw std::invalid_argument(message);
        std::clog << message << '\n';
    }
    const auto metadataTransport = metadata ? metadata : ReliefDownload(downloadReliefMetadata);
    RegionalTerrainInventory inventory(cache, readableReliefProviders(providers));
    std::mutex results;
    std::size_t completed{};
    std::size_t failed{};
    std::string firstFailure;
    const auto started = std::chrono::steady_clock::now();
    std::array<std::size_t, reliefProviderCount> remaining{};
    for (std::size_t i = 0; i < remaining.size(); ++i) remaining[i] = requests.tiles[i].size();
    // What one transfer thread keeps between requests.
    struct Transfer {
        explicit Transfer(bool pack) : copernicus(pack) {}
        RawGridChecks checks;
        CopernicusRelief copernicus;
        std::optional<StagingDirectory> crm;
        std::optional<PackGebco> groups;
    };
    const auto fetch = [&](Source source, std::span<const ReliefTile> tiles, Transfer& transfer) {
        auto& [checks, copernicus, crm, groups] = transfer;
        if (packExport && source == Source::noaaCrm && !offline) crm.emplace(cache);
        if (packExport && source == Source::gebco && !offline)
            groups.emplace(cache, reliefTransport(download), tiles.size());
        for (const auto tile : tiles) {
            if (stop.stop_requested()) return;
            auto grouped = groups ? groups->select(tile) : ReliefDownload{};
            const auto& transport = grouped ? grouped : download;
            const auto name = std::string(sourceName(source)) + ' ' + reliefTileLabel(tile);
            std::string status;
            bool failure = false;
            try {
                auto raster = cachedRaw(cache, source, tile, checks, stop);
                auto rasterSource = source;
                if (!raster) {
                    raster = completeCachedGlo30(cache, source, tile, checks, providers, stop);
                    if (raster) {
                        rasterSource = Source::copernicus30;
                        status = " covered by cached Copernicus GLO-30";
                    }
                }
                if (!raster && source == Source::gebco && providers == defaultReliefProviders()) {
                    const auto etopo = cachedRaw(cache, Source::etopo, tile, checks, stop);
                    if (etopo && etopo.grid.metadata.datum == GridDatum::egm2008) {
                        raster = etopo;
                        rasterSource = Source::etopo;
                        status = " covered by cached ETOPO 2022";
                    }
                }
                const auto hasMetadata = source != Source::usgs || (raster && cachedUsgsDatum(raster.path));
                if (raster && status.empty()) {
                    status = raster.grid.metadata.empty ? " no coverage (cached)" : " cached";
                }
                if (!raster && offline) throw std::runtime_error("no readable cached raster");
                if (!raster || (!offline && !hasMetadata)) {
                    const auto reserve = [&]() -> std::optional<ResourceReservation> {
                        if (!resources) return std::nullopt;
                        const auto bytes = groups ? 8U << 20 : crm ? chartPackageDownloadMemoryBytes : transferMemory(source);
                        auto buffer = resources->reserve(ResourceKind::download, bytes, stop, Priority::visibleRelief);
                        if (!buffer) throw std::runtime_error("relief download memory budget is unavailable");
                        return buffer;
                    };
                    if (!raster) {
                        const auto request = [&] {
                            const auto buffer = reserve();
                            return fetchRaw(cache, source, tile, transport, checks, &copernicus, providers, stop,
                                            crm ? crm->path : fs::path{});
                        };
                        raster = packExport ? packRequest(request) : request();
                        if (stop.stop_requested()) return;
                        if (raster.substitutedGlo30) rasterSource = Source::copernicus30;
                        status = raster.substitutedGlo30 ? " covered by cached Copernicus GLO-30" :
                            !raster.hasElevation() ? " no coverage" : " downloaded";
                    }
                    if (raster && !hasMetadata) {
                        const auto buffer = reserve();
                        if (!fetchUsgsDatums(raster.path, tile, metadataTransport, stop))
                            throw std::runtime_error("3DEP catalogue supplied no usable datum metadata");
                    }
                } else if (!hasMetadata) {
                    throw std::runtime_error("no usable cached 3DEP datum metadata");
                }
                if (!offline && source == Source::gebco && raster &&
                    raster.path == rawPath(cache, source, tile, ".nc")) {
                    // The optional source catalogue does not invalidate a usable elevation.
                    try {
                        const auto identity = relief_detail::rasterIdentity(raster.path, true, stop);
                        status += fetchGebcoTypes(raster.path, identity, tile, transport, checks, stop) ?
                            "; source types stored" : "; source types unavailable";
                    } catch (const std::exception&) {
                        if (stop.stop_requested()) return;
                        status += "; source types unavailable";
                    }
                }
                if (auto input = describeReliefRaster(rasterSource, std::move(raster), checks, stop)) {
                    const RegionalReliefInputs discovered{tile, {{rasterSource, std::move(*input)}}};
                    (void)inventory.registerSources(std::span(&discovered, 1));
                }
            } catch (const std::exception& error) {
                if (stop.stop_requested()) return;
                failure = true;
                status += (status.empty() ? " failed (" : " but datum metadata failed (") +
                          std::string(error.what()) + ')';
            }
            const std::lock_guard lock(results);
            ++completed;
            if (failure && failed++ == 0) firstFailure = name + status;
            if (progress) progress(completed, total, name + status);
            if (--remaining[sourceIndex(source)] == 0 && packExport) {
                std::clog << "Terrain provider " << sourceName(source) << " requests="
                          << requests.tiles[sourceIndex(source)].size() << " seconds="
                          << std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count() << '\n';
            }
        }
    };
    const auto isCopernicus = [](Source source) {
        return source == Source::copernicus30 || source == Source::copernicus90;
    };
    const auto blocks = packExport ? copernicusBlocks(requests) : std::vector<CopernicusBlock>{};
    std::atomic<std::size_t> nextBlock{};
    const auto fetchBlocks = [&] {
        const auto transfer = std::make_unique<Transfer>(true);
        for (auto i = nextBlock++; i < blocks.size() && !stop.stop_requested(); i = nextBlock++) {
            fetch(Source::copernicus30, blocks[i].glo30, *transfer);
            fetch(Source::copernicus90, blocks[i].glo90, *transfer);
        }
    };
    // The viewer allows one transfer per relief provider at a time. A pack
    // reads far more crops from the public Copernicus store, mostly waiting
    // for it, so more workers share those.
    std::vector<std::future<void>> downloads;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (requests.tiles[i].empty() || (packExport && isCopernicus(sources[i]))) continue;
        downloads.push_back(std::async(std::launch::async, [&, i] {
            const auto transfer = std::make_unique<Transfer>(packExport);
            fetch(sources[i], requests.tiles[i], *transfer);
        }));
    }
    for (std::size_t i = 0; i < std::min<std::size_t>(packCopernicusWorkers(), blocks.size()); ++i) {
        downloads.push_back(std::async(std::launch::async, fetchBlocks));
    }
    for (auto& task : downloads) task.get();
    if (stop.stop_requested()) throw std::runtime_error("Relief download canceled");
    // Several processes export one pack. A crop missing from their shared
    // catalog would be missing from the pack.
    if (packExport) inventory.save(stop);
    else (void)inventory.refresh(stop);
    if (failed != 0) {
        throw std::runtime_error(std::to_string(failed) + " of " + std::to_string(total) +
                                 " relief source requests incomplete. " + firstFailure);
    }
}

} // namespace relief_loader_detail

void downloadReliefRasters(Point center, double radiusNm, const fs::path& cache,
                           bool offline, const ResourceManager* resources, const ReliefDownloadProgress& progress,
                           std::stop_token stop, const ReliefDownload& download, const ReliefDownload& metadata,
                           ReliefProviderSelection providers) {
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(radiusNm) ||
        std::abs(center.x) > 180 || std::abs(center.y) > maximumLatitude || radiusNm <= 0 || radiusNm > 500) {
        throw std::invalid_argument("Relief downloads require a valid map center and a radius from 0 to 500 NM");
    }
    const auto radius = radiusNm * 1852.0 / earthRadius;
    const auto extent = prefetchExtent(mercator(center.x, center.y), radius);
    const auto limit = 1 - std::cos(radius) + 8 * std::numeric_limits<double>::epsilon();
    const auto requests = reliefDownloadTiles(extent, center, providers, limit);
    downloadReliefRequests(requests, cache, offline, resources, progress, stop, download, metadata, providers);
}

static ReliefRequests selectBox(Bounds area, ReliefProviderSelection providers) {
    if (!std::isfinite(area.west) || !std::isfinite(area.east) ||
        !std::isfinite(area.south) || !std::isfinite(area.north) ||
        std::abs(area.west) > 180 || std::abs(area.east) > 180 ||
        std::abs(area.south) > 90 || std::abs(area.north) > 90 || area.west == area.east ||
        area.south >= area.north) {
        throw std::invalid_argument("Relief bounds must be west,south,east,north in degrees");
    }
    // Mercator keeps an unwrapped X axis; wrapped tile IDs remain unique.
    if (area.east < area.west) area.east += 360;
    const auto start = mercator(area.west, area.south);
    const auto finish = mercator(area.east, area.north);
    const Bounds extent{start.x, start.y, finish.x, finish.y};
    if (extent.south >= extent.north || extent.west >= extent.east) {
        throw std::invalid_argument("Relief bounds outside the chart projection");
    }
    return reliefDownloadTiles(extent, area.center(), providers);
}

PackReliefPlan planPackRelief(std::span<const Bounds> areas) {
    PackReliefPlan result;
    const auto providers = defaultReliefProviders();
    const auto collect = [&](const auto& self, Bounds box) -> void {
        const auto selected = selectBox(box, providers);
        ++result.windows;
        for (std::size_t i=0; i<selected.tiles.size(); ++i) {
            const auto& tiles = selected.tiles[i];
            result.requests += tiles.size();
            result.tiles[i].insert(result.tiles[i].end(), tiles.begin(), tiles.end());
        }
        // Retain uncapped parent requests as well as those from all four children.
        if (!std::ranges::any_of(selected.capped, [](bool v){ return v; })) return;
        const auto [w,s,e,n] = box;
        if (std::max(e-w,n-s)<0.001) throw std::runtime_error("Relief provider request remains capped");
        for (auto [a,b] : {std::pair{w,(w+e)/2},std::pair{(w+e)/2,e}})
            for (auto [c,d] : {std::pair{s,(s+n)/2},std::pair{(s+n)/2,n}})
                self(self, Bounds{a,c,b,d});
    };
    for (const auto& area : areas) {
        if (area.east <= area.west) throw std::invalid_argument("Split pack windows at the antimeridian");
        collect(collect, area);
    }
    for (auto& tiles : result.tiles) {
        std::ranges::sort(tiles);
        tiles.erase(std::unique(tiles.begin(),tiles.end()),tiles.end());
        result.unique += tiles.size();
    }
    return result;
}

std::vector<PackReliefPlan> splitPackGebco(PackReliefPlan& plan, unsigned processes) {
    auto& tiles = plan.tiles[sourceIndex(Source::gebco)];
    // Every share stays large enough to use the global identifier grid.
    const auto count = std::min<std::size_t>(processes, tiles.size() / (2 * PackGebco::bulkRequests));
    if (count < 2) return {};
    std::ranges::stable_sort(tiles, {}, PackGebco::key);
    std::vector<PackReliefPlan> shares(count);
    auto first = tiles.begin();
    for (std::size_t i = 0; i < count; ++i) {
        auto last = tiles.begin() + static_cast<std::ptrdiff_t>(tiles.size() * (i + 1) / count);
        while (last != tiles.end() && PackGebco::key(*last) == PackGebco::key(*(last - 1))) ++last;
        shares[i].tiles[sourceIndex(Source::gebco)].assign(first, last);
        first = last;
    }
    tiles.clear();
    return shares;
}

// Many workers read neighboring parts of the same remote rasters. The
// environment can still override each of these.
static void enlargeRasterCaches() {
    constexpr std::array settings{
        std::pair{"GDAL_CACHEMAX", "15%"},
        std::pair{"CPL_VSIL_CURL_CHUNK_SIZE", "262144"},
        std::pair{"CPL_VSIL_CURL_CACHE_SIZE", "268435456"},
    };
    for (const auto& [name, value] : settings) {
        if (!CPLGetConfigOption(name, nullptr)) CPLSetConfigOption(name, value);
    }
}

void downloadPackRelief(PackReliefPlan plan, const fs::path& cache, const ReliefDownloadProgress& progress) {
    enlargeRasterCaches();
    // Enough for every worker's crop. The viewer's limits protect its charts.
    ResourceManager resources({.cpuBytes = std::size_t{2} << 30, .temporaryBytes = std::size_t{1} << 30});
    ReliefRequests batch;
    batch.tiles = std::move(plan.tiles);
    std::ranges::stable_sort(batch.tiles[sourceIndex(Source::gebco)], {}, PackGebco::key);
    downloadReliefRequests(batch, cache, false, &resources, progress, {}, {}, {}, defaultReliefProviders(), true);
}

void downloadReliefRasters(Bounds area, const fs::path& cache, bool offline, const ResourceManager* resources,
                           const ReliefDownloadProgress& progress, std::stop_token stop,
                           const ReliefDownload& download, const ReliefDownload& metadata,
                           ReliefProviderSelection providers) {
    const auto requests = selectBox(area, providers);
    downloadReliefRequests(requests, cache, offline, resources, progress, stop, download, metadata, providers);
}

} // namespace chart
