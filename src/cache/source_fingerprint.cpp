/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/preparation_profile.hpp"
#include "platform/files.hpp"
#include "source_fingerprint.hpp"
#include "cache_file.hpp"

#include <openssl/evp.h>
#include <sys/stat.h>

#include <array>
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
std::optional<std::string> sourceIdentity(const std::vector<fs::path>& paths, std::string_view context) {
    std::string identity = "sources-v2\n";
    identity += context;
    const auto nanoseconds = [](const timespec& time) {
        return static_cast<unsigned long long>(static_cast<long long>(time.tv_sec) * 1'000'000'000LL + time.tv_nsec);
    };
    for (const auto& path : paths) {
        chart::platform::FileInfo info {};
        if (chart::platform::stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return std::nullopt;
        identity += '\n';
        identity += path.filename().string();
        identity += '\0';
        for (const auto value : {static_cast<unsigned long long>(info.st_dev),
                                 static_cast<unsigned long long>(info.st_ino),
                                 static_cast<unsigned long long>(info.st_size),
                                 nanoseconds(info.st_mtim), nanoseconds(info.st_ctim)}) {
            identity += ' ';
            identity += std::to_string(value);
        }
    }
    return identity;
}

struct RememberedDigests {
    std::mutex mutex;
    std::unordered_map<std::string, std::string> digests;
};

RememberedDigests& rememberedDigests() {
    static RememberedDigests remembered;
    return remembered;
}

fs::path storedDigest(const fs::path& cacheDirectory, const std::string& identity) {
    return cacheDirectory / "fingerprints" / hashSources({}, {}, identity);
}

void rememberDigest(const std::string& identity, const std::string& digest, const fs::path& cacheDirectory) {
    {
        auto& remembered = rememberedDigests();
        const std::scoped_lock lock(remembered.mutex);
        remembered.digests.insert_or_assign(identity, digest);
    }
    if (cacheDirectory.empty()) return;
    const auto line = digest + '\n';
    try {
        publishFile(storedDigest(cacheDirectory, identity),
                    {std::span(reinterpret_cast<const std::uint8_t*>(line.data()), line.size())});
    } catch (const std::exception&) {
    }
}

} // namespace

// Digests are kept in memory and in the cache, keyed by the files' identity,
// so unchanged sources are hashed once.
std::string fingerprintSources(const std::vector<fs::path>& paths, std::stop_token stop,
                               std::string_view context, const fs::path& cacheDirectory) {
    prep::Timer timer(prep::fingerprint, !paths.empty());
    if (paths.empty()) return hashSources(paths, stop, context);
    const auto identity = sourceIdentity(paths, context);
    if (!identity) return hashSources(paths, stop, context);

    {
        auto& remembered = rememberedDigests();
        const std::scoped_lock lock(remembered.mutex);
        if (const auto found = remembered.digests.find(*identity); found != remembered.digests.end()) {
            return found->second;
        }
    }
    if (!cacheDirectory.empty()) {
        const auto stored = storedDigest(cacheDirectory, *identity);
        std::ifstream input(stored);
        std::string digest;
        if (input >> digest && isCacheDigest(digest)) {
            markCacheEntryUsed(stored);
            auto& remembered = rememberedDigests();
            const std::scoped_lock lock(remembered.mutex);
            remembered.digests.insert_or_assign(*identity, digest);
            return digest;
        }
    }
    auto digest = hashSources(paths, stop, context);
    // Remember the digest only if the files did not change while being read.
    if (sourceIdentity(paths, context) == identity) rememberDigest(*identity, digest, cacheDirectory);
    return digest;
}

void rememberRenamedSource(const fs::path& from, const fs::path& to, const std::string& digest,
                           const fs::path& cacheDirectory) {
    if (from.filename() != to.filename()) return;
    if (const auto identity = sourceIdentity({to}, {})) rememberDigest(*identity, digest, cacheDirectory);
}

} // namespace chart
