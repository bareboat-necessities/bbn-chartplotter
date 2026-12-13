/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/http_fetch.hpp"
#include "noaa/noaa_cell.hpp"
#include "scheduler/resource_manager.hpp"

#include <stdexcept>
#include <string>
#include <system_error>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t maxCatalogBytes = 128ULL << 20;

} // namespace

fs::path downloadNoaaCell(std::string_view cell, const fs::path& dir, bool refresh, std::stop_token stop,
                          const fs::path& current) {
    const auto id = normalizeNoaaCell(cell);
    const auto url = "https://www.charts.noaa.gov/ENCs/" + id + ".zip";
    const auto zip = dir / (id + ".zip");
    if (!refresh && fs::is_regular_file(fs::symlink_status(zip))) return zip;
    return downloadChartPackage(url, zip, maxEncArchiveBytes, [&](const fs::path& path) {
        validateNoaaCellArchive(path, id, stop);
    }, stop, refresh ? current : fs::path{});
}

fs::path downloadChartPackage(std::string_view url, const fs::path& destination, std::uint64_t limit,
                              const PackageValidator& validate, std::stop_token stop, const fs::path& current,
                              long timeoutSeconds, const ResourceManager* resources, const DownloadProgress& progress,
                              bool checkPayloadSpace) {
    if (stop.stop_requested()) throw DownloadCanceled();
    if (!destination.parent_path().empty()) fs::create_directories(destination.parent_path());
    auto part = destination;
    part += ".part";
    const auto partVersion = httpValidatorFile(part);
    const auto discardPart = [&] {
        std::error_code ignored;
        fs::remove(part, ignored);
        fs::remove(partVersion, ignored);
    };
    HttpFetchOptions options;
    options.timeoutSeconds = timeoutSeconds;
    options.identityEncoding = true;
    options.receiveBufferBytes = 256L << 10;
    if (progress) options.progress = &progress;
    options.checkpointValidator = &partVersion;
    options.checkPayloadSpace = checkPayloadSpace;
    const bool conditional = !current.empty() && fs::is_regular_file(current);
    if (conditional) options.unless = readHttpValidator(httpValidatorFile(current));
    std::error_code error;
    const auto stored = fs::file_size(part, error);
    const auto version = readHttpValidator(partVersion);
    const auto& ifRange = !version.etag.empty() && !version.etag.starts_with("W/") ? version.etag : version.lastModified;
    if (!error && stored > 0 && stored < limit && !ifRange.empty()) {
        options.resumeFrom = stored;
        options.ifRange = ifRange;
    } else {
        discardPart();
    }

    HttpFetchResult result;
    const auto fetch = [&] {
        auto memory = resources ? resources->tryReserve(ResourceKind::download, chartPackageDownloadMemoryBytes)
                                : std::optional<ResourceReservation>(std::in_place);
        if (!memory) throw ResourcePressure("Chart package download exceeds the memory budget");
        try {
            fetchHttps(std::string(url), part, limit, stop, options, result);
        } catch (...) {
            // Keep what arrived of a full or continued body for a later attempt.
            if (!result.rangeRefused && result.bytes && result.status == (options.resumeFrom ? 206 : 200) &&
                !result.validator.empty()) {
                writeHttpValidator(partVersion, result.validator);
            } else if (options.resumeFrom == 0) {
                discardPart();
            }
            throw;
        }
    };
    try {
        fetch();
    } catch (...) {
        // A transport failure keeps the bytes received so far for the next
        // attempt. Start again only when the server answered without
        // continuing the stored version.
        if (!result.rangeRefused || stop.stop_requested()) throw;
        discardPart();
        options.resumeFrom = 0;
        options.ifRange.clear();
        fetch();
    }
    if (result.status == 304) {
        if (options.resumeFrom == 0) discardPart();
        if (conditional) return current;
        throw std::runtime_error("Server answered an unconditional download as unchanged: " + std::string(url));
    }
    try {
        validate(part);
    } catch (...) {
        if (stop.stop_requested()) throw;
        discardPart();
        if (options.resumeFrom == 0) throw;
        // The stored bytes did not belong to this version after all; fetch it whole.
        options.resumeFrom = 0;
        options.ifRange.clear();
        fetch();
        validate(part);
    }
    fs::rename(part, destination);
    writeHttpValidator(httpValidatorFile(destination), result.validator);
    fs::remove(partVersion, error);
    return destination;
}

void commitChartDownload(const fs::path& staged, const fs::path& saved) {
    if (staged == saved) return;
    fs::rename(staged, saved);
    std::error_code error;
    if (fs::exists(httpValidatorFile(staged), error)) {
        fs::rename(httpValidatorFile(staged), httpValidatorFile(saved), error);
    } else {
        fs::remove(httpValidatorFile(saved), error);
    }
}

void discardChartDownload(const fs::path& staged) noexcept {
    std::error_code ignored;
    fs::remove(staged, ignored);
    try {
        fs::remove(httpValidatorFile(staged), ignored);
    } catch (...) {
        // Path construction failed; the leftover validator only costs space.
    }
}

bool downloadNoaaCatalogXml(const fs::path& destination, std::stop_token stop, const fs::path& current) {
    return downloadChartCatalogue("https://www.charts.noaa.gov/ENCs/ENCProdCat_19115.xml",
                                  destination, maxCatalogBytes, stop, current);
}

bool downloadChartCatalogue(std::string_view url, const fs::path& destination, std::uint64_t limit,
                            std::stop_token stop, const fs::path& current) {
    HttpFetchOptions options;
    if (!current.empty() && fs::is_regular_file(current)) options.unless = readHttpValidator(httpValidatorFile(current));
    // Receive into a separate file, so an unchanged catalog leaves destination as it was.
    auto incoming = destination;
    incoming += ".download";
    std::error_code error;
    HttpFetchResult result;
    try {
        fetchHttps(std::string(url), incoming, limit, stop, options, result);
    } catch (...) {
        fs::remove(incoming, error);
        throw;
    }
    if (result.status == 304) {
        fs::remove(incoming, error);
        return false;
    }
    fs::rename(incoming, destination);
    writeHttpValidator(httpValidatorFile(destination), result.validator);
    return true;
}

void downloadPortrayalBundle(std::string_view url, const fs::path& destination, std::stop_token stop) {
    fetchHttps(std::string(url), destination, maxCatalogBytes, stop);
}

void downloadReliefRaster(std::string_view url, const fs::path& destination, std::stop_token stop) {
    const auto* header = destination.extension() == ".tif" ? "Accept: image/tiff" : "Accept: application/x-netcdf";
    fetchHttps(std::string(url), destination, 8ULL << 20, stop, 15L, header);
}

void downloadReliefMetadata(std::string_view url, const fs::path& destination, std::stop_token stop) {
    fetchHttps(std::string(url), destination, 64ULL << 10, stop, 15L, "Accept: application/json");
}

void downloadVdatumAnswer(std::string_view url, const fs::path& destination, std::stop_token stop) {
    HttpFetchOptions options;
    options.timeoutSeconds = 60;
    options.accept = "Accept: application/json";
    // VDatum sends nothing until its answer is ready.
    options.lowSpeedSeconds = 0;
    HttpFetchResult result;
    fetchHttps(std::string(url), destination, 64ULL << 10, stop, options, result);
}

void downloadNoaaDisplayImage(std::string_view query, const fs::path& destination, std::stop_token stop) {
    constexpr std::string_view endpoint = "https://gis.charttools.noaa.gov/arcgis/rest/services/MCS/ENCOnline/"
                                          "MapServer/exts/MaritimeChartService/WMSServer?";
    fetchHttps(std::string(endpoint).append(query), destination, maxNoaaDisplayImageBytes, stop, 30L);
}

} // namespace chart
