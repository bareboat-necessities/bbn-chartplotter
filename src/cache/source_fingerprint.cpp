/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/cache_paths.hpp"
#include "cache/preparation_profile.hpp"
#include "platform/files.hpp"
#include "source_fingerprint.hpp"
#include "cache_file.hpp"

#include <openssl/evp.h>
#include <sys/stat.h>

#include <array>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>

namespace chart {
namespace {

namespace fs = std::filesystem;

std::string hashSources(const std::vector<fs::path>& paths, std::stop_token stop, std::string_view context) {
    using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Digest digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Could not initialize the chart source hash");
    }
    auto update = [&](const void* data, std::size_t size) {
        if (EVP_DigestUpdate(digest.get(), data, size) != 1) {
            throw std::runtime_error("Could not hash chart source");
        }
    };
    if (!context.empty()) {
        update(context.data(), context.size());
    }
    std::array<char, 64 * 1024> buffer{};
    for (const auto& path : paths) {
        if (stop.stop_requested()) throw std::runtime_error("Chart preparation canceled");
        const std::string name = path.filename().string();
        const std::string length = std::to_string(fs::file_size(path));
        update(name.c_str(), name.size() + 1);
        update(length.c_str(), length.size() + 1);

        std::ifstream input(path, std::ios::binary);
        if (!input) {
            throw std::runtime_error("Cannot read chart source " + path.string());
        }
        while (input.read(buffer.data(), buffer.size()) || input.gcount() != 0) {
            if (stop.stop_requested()) throw std::runtime_error("Chart preparation canceled");
            update(buffer.data(), static_cast<std::size_t>(input.gcount()));
        }
        if (!input.eof() || input.bad()) {
            throw std::runtime_error("Cannot hash chart source " + path.string());
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned length{};
    if (EVP_DigestFinal_ex(digest.get(), bytes.data(), &length) != 1) {
        throw std::runtime_error("Could not finish the chart source hash");
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string key;
    key.reserve(static_cast<std::size_t>(length) * 2);
    for (unsigned i = 0; i < length; ++i) {
        key += hex[bytes[i] >> 4U];
        key += hex[bytes[i] & 15U];
    }
    return key;
}

// Identity of the inputs as the file system reports it. Equal identities mean
// the files were not rewritten, so their stored digest still applies. The
// change time catches rewrites that restore the modification time; a rename
// also updates it, which costs one extra hash after a download is committed.
// Device and inode numbers make this identity local to one machine.
struct SourceStatus {
    std::string identity;
    std::vector<chart::platform::FileInfo> files;
    bool operator==(const SourceStatus& other) const { return identity == other.identity; }
};

std::optional<SourceStatus> sourceStatus(const std::vector<fs::path>& paths, std::string_view context) {
    SourceStatus status{"sources-v2\n", {}};
    status.identity += context;
    const auto nanoseconds = [](const timespec& time) {
        return static_cast<unsigned long long>(static_cast<long long>(time.tv_sec) * 1'000'000'000LL + time.tv_nsec);
    };
    for (const auto& path : paths) {
        chart::platform::FileInfo info {};
        if (chart::platform::stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return std::nullopt;
        status.identity += '\n';
        status.identity += path.filename().string();
        status.identity += '\0';
        for (const auto value : {static_cast<unsigned long long>(info.st_dev),
                                 static_cast<unsigned long long>(info.st_ino),
                                 static_cast<unsigned long long>(info.st_size),
                                 nanoseconds(info.st_mtim), nanoseconds(info.st_ctim)}) {
            status.identity += ' ';
            status.identity += std::to_string(value);
        }
        status.files.push_back(info);
    }
    return status;
}

// Inputs inside the cache are also recognized by their place in the cache,
// size and modification time. Archives and copies that keep timestamps
// reproduce these on another machine or operating system, so an unpacked
// cache does not read its sources again. Seconds since the Unix epoch are
// the same on every platform. Their fractions are stored in the record,
// because an archive may keep only whole seconds.
std::optional<std::string> portableName(const std::vector<fs::path>& paths, const SourceStatus& status,
                                        std::string_view context, const fs::path& cacheDirectory) {
    std::string identity = "sources-portable-v1\n";
    identity += context;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        // Classify the file that is read, so a link in the cache to a file
        // elsewhere is treated like that file.
        std::error_code error;
        const auto resolved = fs::canonical(paths[i], error);
        if (error) return std::nullopt;
        const auto location = cacheRecordPath(cacheDirectory, resolved);
        if (location.empty() || absolutePathText(location)) return std::nullopt;
        identity += '\n';
        identity += location;
        // The digest names the file as the caller does, such as a link.
        identity += '\0';
        identity += portablePathText(paths[i].filename());
        identity += '\0';
        identity += std::to_string(status.files[i].st_size);
        identity += ' ';
        identity += std::to_string(static_cast<long long>(status.files[i].st_mtim.tv_sec));
    }
    return hashSources({}, {}, identity);
}

std::string portableFractions(const SourceStatus& status) {
    std::string fractions;
    for (const auto& info : status.files) {
        if (!fractions.empty()) fractions += ' ';
        fractions += std::to_string(info.st_mtim.tv_nsec);
    }
    return fractions;
}

// A file can be replaced within one tick of its timestamp clock, keeping the
// same modification time. Record its location only once that time is
// further in the past than any supported file system's resolution: two
// seconds for whole-second times (FAT keeps even seconds), a tenth of a
// second otherwise.
bool settled(const SourceStatus& status) {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    for (const auto& info : status.files) {
        const auto modified = std::chrono::seconds(info.st_mtim.tv_sec) + std::chrono::nanoseconds(info.st_mtim.tv_nsec);
        const auto resolution = info.st_mtim.tv_nsec == 0 ? std::chrono::nanoseconds(std::chrono::seconds(2))
                                                          : std::chrono::nanoseconds(std::chrono::milliseconds(100));
        if (now - modified <= resolution) return false;
    }
    return true;
}

struct Remembered {
    std::string digest;
    // Whether the portable record no longer needs writing.
    bool portable{};
};

struct RememberedDigests {
    std::mutex mutex;
    std::unordered_map<std::string, Remembered> digests;
};

RememberedDigests& rememberedDigests() {
    static RememberedDigests remembered;
    return remembered;
}

fs::path fingerprintDirectory(const fs::path& cacheDirectory) {
    return cacheDirectory / "fingerprints";
}

fs::path storedDigest(const fs::path& cacheDirectory, const std::string& identity) {
    return fingerprintDirectory(cacheDirectory) / hashSources({}, {}, identity);
}

void publishText(const fs::path& path, const std::string& text) {
    try {
        publishFile(path, {std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())});
    } catch (const std::exception&) {
    }
}

void remember(const std::string& identity, const std::string& digest, bool portable) {
    auto& remembered = rememberedDigests();
    const std::scoped_lock lock(remembered.mutex);
    remembered.digests.insert_or_assign(identity, Remembered{digest, portable});
}

// The machine's memo names the portable record, so a use of one keeps the
// other from being pruned.
void rememberDigest(const SourceStatus& status, const std::string& digest, const fs::path& cacheDirectory,
                    const std::string& portable = {}) {
    remember(status.identity, digest, !portable.empty());
    if (cacheDirectory.empty()) return;
    publishText(storedDigest(cacheDirectory, status.identity), digest + '\n' + portable + (portable.empty() ? "" : "\n"));
}

// Publish the portable record once the inputs are settled. Returns whether
// nothing remains to be recorded.
bool recordPortable(const std::vector<fs::path>& paths, const SourceStatus& status, std::string_view context,
                    const fs::path& cacheDirectory, const std::string& digest) {
    const auto name = portableName(paths, status, context, cacheDirectory);
    if (!name) {
        remember(status.identity, digest, true);
        return true;
    }
    if (!settled(status)) return false;
    publishText(fingerprintDirectory(cacheDirectory) / *name, digest + '\n' + portableFractions(status) + '\n');
    rememberDigest(status, digest, cacheDirectory, *name);
    return true;
}

std::optional<std::string> portableDigest(const std::vector<fs::path>& paths, const SourceStatus& status,
                                          std::string_view context, const fs::path& cacheDirectory,
                                          std::string& name) {
    const auto portable = portableName(paths, status, context, cacheDirectory);
    if (!portable) return std::nullopt;
    const auto record = fingerprintDirectory(cacheDirectory) / *portable;
    std::ifstream input(record);
    std::string digest;
    if (!(input >> digest) || !isCacheDigest(digest)) return std::nullopt;
    for (const auto& info : status.files) {
        long long fraction{};
        // A copy that keeps whole seconds only has no fraction left.
        if (!(input >> fraction) || (fraction != info.st_mtim.tv_nsec && info.st_mtim.tv_nsec != 0)) {
            return std::nullopt;
        }
    }
    markCacheEntryUsed(record);
    name = *portable;
    return digest;
}

} // namespace

// Digests are kept in memory and in the cache, keyed by the files' identity,
// so unchanged sources are hashed once.
std::string fingerprintSources(const std::vector<fs::path>& paths, std::stop_token stop,
                               std::string_view context, const fs::path& cacheDirectory) {
    prep::Timer timer(prep::fingerprint, !paths.empty());
    if (paths.empty()) return hashSources(paths, stop, context);
    const auto status = sourceStatus(paths, context);
    if (!status) return hashSources(paths, stop, context);

    std::optional<Remembered> known;
    {
        auto& remembered = rememberedDigests();
        const std::scoped_lock lock(remembered.mutex);
        if (const auto found = remembered.digests.find(status->identity); found != remembered.digests.end()) {
            known = found->second;
        }
    }
    if (known) {
        if (!known->portable && !cacheDirectory.empty()) recordPortable(paths, *status, context, cacheDirectory, known->digest);
        return known->digest;
    }
    if (!cacheDirectory.empty()) {
        const auto stored = storedDigest(cacheDirectory, status->identity);
        std::ifstream input(stored);
        std::string digest, portable;
        if (input >> digest && isCacheDigest(digest)) {
            markCacheEntryUsed(stored);
            if (input >> portable && isCacheDigest(portable)) {
                markCacheEntryUsed(fingerprintDirectory(cacheDirectory) / portable);
                remember(status->identity, digest, true);
            } else if (!recordPortable(paths, *status, context, cacheDirectory, digest)) {
                remember(status->identity, digest, false);
            }
            return digest;
        }
        std::string name;
        if (auto copied = portableDigest(paths, *status, context, cacheDirectory, name)) {
            rememberDigest(*status, *copied, cacheDirectory, name);
            return *copied;
        }
    }
    auto digest = hashSources(paths, stop, context);
    // Remember the digest only if the files did not change while being read.
    if (sourceStatus(paths, context) == status) {
        rememberDigest(*status, digest, cacheDirectory);
        if (!cacheDirectory.empty()) recordPortable(paths, *status, context, cacheDirectory, digest);
    }
    return digest;
}

void rememberRenamedSource(const fs::path& from, const fs::path& to, const std::string& digest,
                           const fs::path& cacheDirectory) {
    if (from.filename() != to.filename()) return;
    if (const auto status = sourceStatus({to}, {})) {
        rememberDigest(*status, digest, cacheDirectory);
        if (!cacheDirectory.empty()) recordPortable({to}, *status, {}, cacheDirectory, digest);
    }
}

} // namespace chart
