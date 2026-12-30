#pragma once
#include "common.hpp"
#include "view.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>
namespace chart_api::chart {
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
    validating, registering, installed, paused, cancelled, failed, waitingForInstall,
    checkingSaved, preparingSymbols, saving, retrying
};
struct PackInstallProgress {
    std::string packId;
    PackInstallStage stage{};
    std::uint64_t bytesDownloaded{}, bytesToDownload{}, bytesExtracted{}, bytesToExtract{};
    double bytesPerSecond{};
    std::optional<double> overallFraction;
    std::optional<std::chrono::seconds> remaining;
    std::string message;
    unsigned activeTransfers{};
    // A complete revision left before activation only needs validation.
    std::uint64_t savedRevisionBytes{};
    [[nodiscard]] std::uint64_t validationBytes() const { return bytesToExtract + savedRevisionBytes; }
    [[nodiscard]] std::uint64_t workBytes() const { return bytesToDownload + bytesToExtract + validationBytes(); }
};
struct PackCatalogue;
struct PackRequest {
    PackAction action{PackAction::installed};
    std::vector<std::string> ids, regions;
    std::vector<PackCollection> collections;
    std::vector<GeoBounds> bounds;
    std::vector<Radius> radii;
    // For one local file, shapes and matchingTerrain include available
    // companions from its folder. A folder already selects all its packs.
    std::vector<std::filesystem::path> media;
    bool matchingTerrain{}, shapes{}, tidesCurrents{}, preview{}, acceptNoaaAgreement{}, allInstalled{};
    // Invoked serially by storage and transfer workers. Copy events before posting to a UI thread.
    std::function<void(const PackInstallProgress&)> onProgress{};
    bool ensurePortrayal{};
    // Delete the revisions that an installation or update replaces. One that a
    // reader still uses, or that cannot be deleted, stays until PackAction::prune.
    bool pruneReplaced{};
    // Pass the available or preview report's snapshot to install the exact
    // revisions reviewed by the user. installMedia rejects changes to the
    // reviewed files. Actions other than install and installMedia ignore it.
    std::shared_ptr<const PackCatalogue> catalogue{};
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
    std::string provider;
    // Bytes still to fetch after accounting for the local revision and partial volumes.
    // Absent if no estimate is available.
    std::optional<std::uint64_t> remainingBytes;
};
// Compare an availablePacks() entry with the installed revision.
[[nodiscard]] inline bool packCurrent(const PackInfo& pack) {
    return !pack.outdated && !pack.installedExpired && !pack.installedRevision.empty() &&
           pack.installedRevision == pack.revision;
}

[[nodiscard]] inline bool packAvailable(const PackInfo& pack) {
    return !pack.installedOnly && !pack.offerExpired;
}

// The publisher offers another revision of an installed pack.
[[nodiscard]] inline bool packUpdate(const PackInfo& pack) {
    return !pack.installedRevision.empty() && !packCurrent(pack) && packAvailable(pack);
}

[[nodiscard]] inline std::uint64_t transferBytes(const PackInfo& pack) {
    return packCurrent(pack) ? 0 : pack.remainingBytes.value_or(pack.compressedBytes);
}

struct PackReport {
    bool requiresNoaaAgreement{};
    std::vector<PackInfo> packs;
    std::vector<std::string> activated, removed, verified;
    std::uint64_t availableBytes{}, downloadBytes{}, installationBytes{}, temporaryBytes{};

    std::shared_ptr<const PackCatalogue> catalogue{};

    [[nodiscard]] bool fitsStorage() const {
        constexpr std::uint64_t reserve = 16ULL << 20;
        return (!installationBytes && !temporaryBytes) ||
               (availableBytes > reserve && installationBytes < availableBytes - reserve &&
                temporaryBytes < availableBytes - reserve - installationBytes);
    }
};
} // namespace chart_api::chart
