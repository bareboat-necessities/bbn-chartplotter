/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/dataset_generation.hpp"
#include "cache/source_fingerprint.hpp"
#include "cache/cache_paths.hpp"
#include "cache/cache_file.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace chart {

namespace fs = std::filesystem;

namespace {

int openGenerationPath(const fs::path& path, int flags) {
    const int descriptor = chart::platform::open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | flags, 0600);
    if (descriptor < 0 || (flags & O_DIRECTORY)) return descriptor;

    chart::platform::FileInfo info {};
    const int inspected = chart::platform::fstat(descriptor, &info);
    if (inspected == 0 && S_ISREG(info.st_mode)) return descriptor;
    const int error = inspected == 0 ? EINVAL : errno;
    chart::platform::close(descriptor);
    errno = error;
    return -1;
}

} // namespace

bool datasetGenerationFingerprint(std::string_view fingerprint) {
    return isCacheDigest(fingerprint);
}

std::string datasetSourceRecord(const fs::path& cacheDirectory, std::string_view source) {
    if (!absolutePathText(source)) return std::string(source);
    return cacheRecordPath(cacheDirectory, pathFromPortableText(source));
}

std::string generationLedgerEntry(const fs::path& cacheDirectory, const fs::path& database) {
    return cacheRecordPath(cacheDirectory, database);
}

fs::path generationLedger(const fs::path& bundle, std::string_view entry, std::stop_token stop) {
    return bundle / generationLedgerDirectory / fingerprintSources({}, stop, entry);
}

fs::path generationLedgerDatabase(const fs::path& cacheDirectory, const fs::path& ledger) {
    const auto bytes = readWholeFile(ledger, 16 * 1024);
    const std::string_view entry(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (entry.empty()) throw std::runtime_error("Missing chart feature index");
    // Entries are relative to the cache, which may itself be named relative
    // to the working directory, as with --cache-dir cache.
    std::error_code error;
    auto root = fs::absolute(cacheDirectory, error);
    if (error) root.clear();
    auto database = resolveCacheRecordPath(root, entry);
    if (!database.has_root_path() || !fs::is_regular_file(database, error)) {
        throw std::runtime_error("Missing chart feature index");
    }
    return database;
}

fs::path datasetGenerationLock(const fs::path& bundle) {
    return bundle.string() + ".lease";
}

int openDatasetGenerationLease(const fs::path& bundle, bool create) {
    return openGenerationPath(datasetGenerationLock(bundle), create ? O_CREAT : 0);
}

DatasetGeneration::DatasetGeneration(const fs::path& cacheDirectory, DatasetVersionRef version,
                                     fs::path featureDatabase, std::stop_token stop, bool packed)
    : version_(std::move(version)), featureDatabase_(std::move(featureDatabase)),
      bundle_(cacheDirectory / generationDirectory / version_.fingerprint) {
    if (!datasetGenerationFingerprint(version_.fingerprint)) throw std::invalid_argument("Invalid generation digest");
    // Feature rows and inventory revisions name the same source. Use the
    // cache-relative spelling that the inventory stores.
    version_.source = datasetSourceRecord(cacheDirectory, version_.source);
    if (packed) {
        // Versions are retired as a unit. Never create files inside a pack.
        auto lease = cacheDirectory;
        lease += ".lease";
        lease_ = openGenerationPath(lease, O_CREAT);
    } else {
        fs::create_directories(bundle_.parent_path());
        lease_ = openDatasetGenerationLease(bundle_, true);
    }
    if (lease_ < 0) throw std::system_error(errno, std::generic_category(), "Open chart generation lease");
    try {
        while (chart::platform::flock(lease_, LOCK_SH | LOCK_NB) != 0) {
            const auto error = errno;
            if (stop.stop_requested()) throw std::runtime_error("Chart generation lease canceled");
            if (error != EWOULDBLOCK && error != EINTR) {
                throw std::system_error(error, std::generic_category(), "Lock chart generation lease");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } catch (...) {
        chart::platform::close(lease_);
        throw;
    }
}

DatasetGeneration::~DatasetGeneration() { chart::platform::close(lease_); }

namespace {

void syncPath(const fs::path& path, int flags) {
    const auto fd = openGenerationPath(path, flags);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Open " + path.string());
    int error{};
    prep::Timer timer(flags & O_DIRECTORY ? prep::directorySync : prep::fileSync);
    while (chart::platform::fsync(fd) != 0) {
        if (errno == EINTR) continue;
        error = errno;
        break;
    }
    chart::platform::close(fd);
    if (error) throw std::system_error(error, std::generic_category(), "Sync " + path.string());
}

} // namespace

void syncGenerationDirectory(const fs::path& directory, const fs::path& cacheRoot) {
    const auto relative = directory.lexically_normal().lexically_relative(cacheRoot.lexically_normal());
    if (relative.empty() || *relative.begin() == "..") {
        throw std::invalid_argument("Generation directory outside chart cache");
    }
    for (auto path = relative; !path.empty() && path != "."; path = path.parent_path()) {
        syncPath(cacheRoot / path, O_DIRECTORY);
    }
    syncPath(cacheRoot, O_DIRECTORY);
}

void syncGenerationArtifact(const fs::path& artifact, const fs::path& cacheRoot) {
    syncGenerationArtifacts(std::span(&artifact, 1), cacheRoot);
}

void syncGenerationArtifacts(std::span<const fs::path> artifacts, const fs::path& cacheRoot, std::stop_token stop) {
    if (artifacts.empty()) return;
    // A slow card can take seconds per file.
    const auto checkStop = [&] {
        if (stop.stop_requested()) throw std::runtime_error("Chart generation sync canceled");
    };
    std::set<fs::path, std::greater<>> directories;
    const auto root = cacheRoot.lexically_normal();
    for (const auto& artifact : artifacts) {
        const auto relative = artifact.lexically_normal().lexically_relative(root);
        if (relative.empty() || *relative.begin() == "..") {
            throw std::invalid_argument("Generation artifact outside chart cache");
        }
        checkStop();
        syncPath(artifact, 0);
        for (auto parent = relative.parent_path(); !parent.empty(); parent = parent.parent_path()) {
            directories.insert(parent);
        }
    }
    // A child path sorts after its parent. Flush children first and sync
    // every shared directory once after all contents are on disk.
    for (const auto& directory : directories) {
        checkStop();
        syncPath(cacheRoot / directory, O_DIRECTORY);
    }
    syncPath(cacheRoot, O_DIRECTORY);
}

} // namespace chart
