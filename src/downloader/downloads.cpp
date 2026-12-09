/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/http_fetch.hpp"
#include "noaa/noaa_cell.hpp"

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
    const auto directory = dir.empty() ? fs::path(".") : dir;
    const auto zip = directory / (id + ".zip");
    if (!refresh && fs::is_regular_file(fs::symlink_status(zip))) {
        return zip;
    }
    fs::create_directories(directory);
    const auto url = "https://www.charts.noaa.gov/ENCs/" + id + ".zip";
    // A cancelled transfer leaves its bytes and their server version here, so
    // the next attempt asks only for the rest. Callers hold the cell's lock.
    const auto part = directory / (id + ".zip.part");
    const auto partVersion = httpValidatorFile(part);
    const auto discardPart = [&] {
        std::error_code ignored;
        fs::remove(part, ignored);
        fs::remove(partVersion, ignored);
    };
    HttpFetchOptions options;
    // A refresh downloads the archive only if NOAA has changed it.
    const bool conditional = refresh && !current.empty() && fs::is_regular_file(current);
    if (conditional) options.unless = readHttpValidator(httpValidatorFile(current));
    std::error_code error;
    const auto stored = fs::file_size(part, error);
    const auto version = readHttpValidator(partVersion);
    if (!error && stored > 0 && !version.empty()) {
        options.resumeFrom = stored;
        options.ifRange = version.etag.empty() ? version.lastModified : version.etag;
    } else {
        discardPart();
    }

    HttpFetchResult result;
    const auto fetch = [&] {
        try {
            fetchHttps(url, part, maxEncArchiveBytes, stop, options, result);
        } catch (...) {
            // Keep what arrived of a full or continued body for a later attempt.
            if ((result.status == 200 || result.status == 206) && !result.validator.empty()) {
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
        if (options.resumeFrom == 0 || stop.stop_requested() || result.status == 0 || result.status == 206) throw;
        discardPart();
        options.resumeFrom = 0;
        options.ifRange.clear();
        fetch();
    }
    if (result.status == 304) {
        if (options.resumeFrom == 0) discardPart();
        if (conditional) return current;
        throw std::runtime_error("NOAA answered an unconditional download as unchanged: " + url);
    }
    try {
        validateNoaaCellArchive(part, id, stop);
    } catch (...) {
        if (stop.stop_requested()) throw;
        discardPart();
        if (options.resumeFrom == 0) throw;
        // The stored bytes did not belong to this version after all; fetch it whole.
        options.resumeFrom = 0;
        options.ifRange.clear();
        fetch();
        validateNoaaCellArchive(part, id, stop);
    }
    fs::rename(part, zip);
    writeHttpValidator(httpValidatorFile(zip), result.validator);
    fs::remove(partVersion, error);
    return zip;
}

void commitNoaaCell(const fs::path& staged, const fs::path& saved) {
    if (staged == saved) return;
    fs::rename(staged, saved);
    std::error_code error;
    if (fs::exists(httpValidatorFile(staged), error)) {
        fs::rename(httpValidatorFile(staged), httpValidatorFile(saved), error);
    } else {
        fs::remove(httpValidatorFile(saved), error);
    }
}

void discardNoaaCell(const fs::path& staged) noexcept {
    std::error_code ignored;
    fs::remove(staged, ignored);
    try {
        fs::remove(httpValidatorFile(staged), ignored);
    } catch (...) {
        // Path construction failed; the leftover validator only costs space.
    }
}

bool downloadNoaaCatalogXml(const fs::path& destination, std::stop_token stop, const fs::path& current) {
    HttpFetchOptions options;
    if (!current.empty() && fs::is_regular_file(current)) options.unless = readHttpValidator(httpValidatorFile(current));
    // Receive into a separate file, so an unchanged catalog leaves destination as it was.
    auto incoming = destination;
    incoming += ".download";
    std::error_code error;
    HttpFetchResult result;
    try {
        fetchHttps("https://www.charts.noaa.gov/ENCs/ENCProdCat_19115.xml", incoming, maxCatalogBytes, stop, options,
                  result);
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
