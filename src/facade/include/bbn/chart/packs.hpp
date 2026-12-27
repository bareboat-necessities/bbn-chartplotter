#pragma once
#include "common.hpp"
#include "view.hpp"
#include <filesystem>
#include <functional>
#include <vector>
namespace bbn::chart {
enum class PackAction {
    available,
    installed,
    regions,
    info,
    check,
    install,
    update,
    installMedia,
    verify,
    remove,
    prune
};
struct Radius {
    GeoPosition center;
    double nauticalMiles{};
};
enum class PackCollection { noaa, europe, japan, australia };
enum class PackInstallStage {
    queued, resolvingDependencies, checkingStorage, downloading, verifyingDownload, extracting,
    validating, registering, installed, paused, cancelled, failed
};
struct PackInstallProgress {
    std::string packId;
    PackInstallStage stage{};
    std::uint64_t bytesDownloaded{}, bytesToDownload{}, bytesExtracted{}, bytesToExtract{};
    double bytesPerSecond{};
    std::optional<double> overallFraction;
    std::optional<std::chrono::seconds> remaining;
    std::string message;
};
struct PackRequest {
    PackAction action{PackAction::installed};
    std::vector<std::string> ids, regions;
    std::vector<PackCollection> collections;
    std::vector<GeoBounds> bounds;
    std::vector<Radius> radii;
    std::vector<std::filesystem::path> media;
    bool matchingTerrain{}, shapes{}, tidesCurrents{}, preview{}, acceptNoaaAgreement{}, allInstalled{};
    // Invoked on the storage worker. Copy events before posting to a UI thread.
    std::function<void(const PackInstallProgress&)> onProgress{};
    bool ensurePortrayal{};
};
struct PackInfo {
    std::string id, name, type, region, collection, revision, installedRevision, terrain;
    std::uint64_t compressedBytes{}, installedBytes{};
    std::vector<GeoBounds> bounds;
    bool outdated{}, expired{}, requiresNoaaAgreement{}, installedOnly{};
    std::string generatedUtc;
    bool installedExpired{}, offerExpired{};
    // WGS84 MultiPolygon in longitude, latitude order. The first ring is exterior.
    std::vector<std::vector<std::vector<Point>>> coverage;
};
struct PackReport {
    bool requiresNoaaAgreement{};
    std::vector<PackInfo> packs;
    std::vector<std::string> activated, removed, verified;
    std::uint64_t availableBytes{}, downloadBytes{}, installationBytes{}, temporaryBytes{};
};
} // namespace bbn::chart
