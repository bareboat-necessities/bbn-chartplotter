/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/dataset_generation.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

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
    const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | flags, 0600);
    if (descriptor < 0 || (flags & O_DIRECTORY)) return descriptor;

    struct stat info {};
    const int inspected = ::fstat(descriptor, &info);
    if (inspected == 0 && S_ISREG(info.st_mode)) return descriptor;
    const int error = inspected == 0 ? EINVAL : errno;
    ::close(descriptor);
    errno = error;
    return -1;
}

} // namespace

bool datasetGenerationFingerprint(std::string_view fingerprint) {
    return fingerprint.size() == 64 && std::ranges::all_of(fingerprint, [](char character) {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
    });
}

fs::path datasetGenerationLock(const fs::path& bundle) {
    return bundle.string() + ".lease";
}

int openDatasetGenerationLease(const fs::path& bundle, bool create) {
    return openGenerationPath(datasetGenerationLock(bundle), create ? O_CREAT : 0);
}

DatasetGeneration::DatasetGeneration(const fs::path& cacheDirectory, DatasetVersionRef version,
                                     fs::path featureDatabase, std::stop_token stop)
    : version_(std::move(version)), featureDatabase_(std::move(featureDatabase)),
      bundle_(cacheDirectory / generationDirectory / version_.fingerprint) {
    if (!datasetGenerationFingerprint(version_.fingerprint)) throw std::invalid_argument("Invalid generation digest");
    fs::create_directories(bundle_.parent_path());
    lease_ = openDatasetGenerationLease(bundle_, true);
    if (lease_ < 0) throw std::system_error(errno, std::generic_category(), "Open chart generation lease");
    try {
        while (::flock(lease_, LOCK_SH | LOCK_NB) != 0) {
            const auto error = errno;
            if (stop.stop_requested()) throw std::runtime_error("Chart generation lease canceled");
            if (error != EWOULDBLOCK && error != EINTR) {
                throw std::system_error(error, std::generic_category(), "Lock chart generation lease");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } catch (...) {
        ::close(lease_);
        throw;
    }
}

DatasetGeneration::~DatasetGeneration() { ::close(lease_); }

namespace {

void syncPath(const fs::path& path, int flags) {
    const auto fd = openGenerationPath(path, flags);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Open " + path.string());
    int error{};
    while (::fsync(fd) != 0) {
        if (errno == EINTR) continue;
        error = errno;
        break;
    }
    ::close(fd);
    if (error) throw std::system_error(error, std::generic_category(), "Sync " + path.string());
}

} // namespace

void syncGenerationArtifact(const fs::path& artifact, const fs::path& cacheRoot) {
    syncGenerationArtifacts(std::span(&artifact, 1), cacheRoot);
}

void syncGenerationArtifacts(std::span<const fs::path> artifacts, const fs::path& cacheRoot) {
    if (artifacts.empty()) return;
    std::set<fs::path, std::greater<>> directories;
    const auto root = cacheRoot.lexically_normal();
    for (const auto& artifact : artifacts) {
        const auto relative = artifact.lexically_normal().lexically_relative(root);
        if (relative.empty() || *relative.begin() == "..") {
            throw std::invalid_argument("Generation artifact outside chart cache");
        }
        syncPath(artifact, 0);
        for (auto parent = relative.parent_path(); !parent.empty(); parent = parent.parent_path()) {
            directories.insert(parent);
        }
    }
    // A child path sorts after its parent. Flush children first and sync
    // every shared directory once after all contents are on disk.
    for (const auto& directory : directories) syncPath(cacheRoot / directory, O_DIRECTORY);
    syncPath(cacheRoot, O_DIRECTORY);
}

} // namespace chart
