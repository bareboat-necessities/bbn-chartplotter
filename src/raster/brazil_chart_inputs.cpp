/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "raster/brazil_chart_inputs.hpp"

#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "cache/freshness.hpp"
#include "scheduler/resource_manager.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <lzma.h>
#include <openssl/evp.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t snapshotBytes = 247'737'112;
constexpr std::uint64_t maxSnapshotBytes = 256ULL << 20;
constexpr std::uint64_t maxExpandedSnapshotBytes = 1ULL << 30;
constexpr std::size_t maxHeaderBytes = 256 * 1024;
constexpr std::string_view snapshotDigest = "ca6b4a3dd49e8885cf8b600fdadd95127dfca2f04a51843e68e9460d08e0744e";

struct SnapshotMember {
    std::string_view sheet, path;
    std::uint64_t offset, size;
    std::string_view digest;
};

constexpr SnapshotMember snapshotMembers[]{
#include "brazil_snapshot_members.inc"
};

struct SnapshotBlock {
    std::uint64_t compressedOffset, offset, compressedBytes, size;
    std::string_view digest;
};

constexpr SnapshotBlock snapshotBlocks[]{
#include "brazil_snapshot_blocks.inc"
};

using ArchiveReader = std::unique_ptr<archive, decltype(&archive_read_free)>;
using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

class SnapshotDataError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

bool digestMatches(EVP_MD_CTX* digest, std::string_view expected) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned length{};
    if (EVP_DigestFinal_ex(digest, bytes.data(), &length) != 1 || length * 2 != expected.size()) {
        throw std::runtime_error("Cannot finish Brazil raster snapshot digest");
    }
    constexpr std::string_view hex = "0123456789abcdef";
    for (unsigned i = 0; i < length; ++i) {
        if (hex[bytes[i] >> 4] != expected[2 * i] || hex[bytes[i] & 15] != expected[2 * i + 1]) return false;
    }
    return true;
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Brazil raster chart import canceled");
}

std::runtime_error archiveError(archive* reader, const char* operation) {
    const char* message = archive_error_string(reader);
    return std::runtime_error(message ? std::string(operation) + ": " + message : operation);
}

std::string uppercase(std::string_view value) {
    std::string result(value);
    for (char& c : result) {
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    }
    return result;
}

bool chartFile(const fs::path& path) {
    const auto extension = uppercase(path.extension().string());
    return extension == ".BSB" || extension == ".KAP";
}

// Reuse a verified digest only while the inode, size and both change times match.
using SnapshotIdentity = std::array<std::uint64_t, 6>;
std::mutex verifiedSnapshotMutex;
std::optional<SnapshotIdentity> verifiedSnapshot;

std::optional<SnapshotIdentity> snapshotIdentity(const fs::path& path) {
    chart::platform::FileInfo info {};
    if (chart::platform::lstat(path, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_size != static_cast<chart::platform::Offset>(snapshotBytes)) return {};
    return SnapshotIdentity{info.st_dev, info.st_ino, static_cast<std::uint64_t>(info.st_mtim.tv_sec),
        static_cast<std::uint64_t>(info.st_mtim.tv_nsec), static_cast<std::uint64_t>(info.st_ctim.tv_sec),
        static_cast<std::uint64_t>(info.st_ctim.tv_nsec)};
}

void rememberSnapshot(std::optional<SnapshotIdentity> identity) {
    const std::lock_guard lock(verifiedSnapshotMutex);
    verifiedSnapshot = identity;
}

bool matchesDigest(const fs::path& path, std::string_view expected, std::stop_token stop) {
    const Digest digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Cannot initialize the Brazil raster archive digest");
    }
    std::ifstream input(path, std::ios::binary);
    std::array<char, 64 * 1024> buffer{};
    while (input.read(buffer.data(), buffer.size()) || input.gcount() > 0) {
        checkStop(stop);
        if (EVP_DigestUpdate(digest.get(), buffer.data(), static_cast<std::size_t>(input.gcount())) != 1) {
            throw std::runtime_error("Cannot hash the Brazil raster archive");
        }
    }
    if (!input.eof() || input.bad()) throw std::runtime_error("Cannot read the Brazil raster archive: " + path.string());
    return digestMatches(digest.get(), expected);
}

bool matchesSnapshot(const fs::path& path, std::stop_token stop) {
    const auto identity = snapshotIdentity(path);
    if (!identity) return false;
    {
        const std::lock_guard lock(verifiedSnapshotMutex);
        if (verifiedSnapshot == identity) return true;
    }
    if (!matchesDigest(path, snapshotDigest, stop) || snapshotIdentity(path) != identity) return false;
    rememberSnapshot(identity);
    return true;
}

ResourceReservation reserveSnapshotResource(const ResourceManager* resources, ResourceKind kind,
        std::size_t bytes, std::stop_token stop) {
    if (!resources) return {};
    auto reservation = resources->reserve(kind, bytes, stop, currentJobPriority(), std::chrono::milliseconds(350));
    checkStop(stop);
    if (!reservation) throw ResourcePressure("Brazil raster snapshot exceeds the available resource budget");
    return std::move(*reservation);
}

fs::path ensureSnapshot(const fs::path& cacheDirectory, std::stop_token stop,
        const ResourceManager* resources, bool respectBackoff, bool offline) {
    const auto destination = brazilRasterSnapshotPath(cacheDirectory);
    if (offline && !hasCachedBrazilRasterSnapshot(cacheDirectory)) {
        throw std::runtime_error("Brazil raster snapshot is not cached");
    }
    fs::create_directories(destination.parent_path());
    const CacheLock lock(destination.string() + ".lock", stop);
    if (matchesSnapshot(destination, stop)) {
        markCacheEntryUsed(destination);
        rememberSnapshot(snapshotIdentity(destination));
        return destination;
    }
    if (offline) throw std::runtime_error("Cached Brazil raster archive does not match the pinned SHA-256");
    if (respectBackoff) {
        const auto status = readRefreshStatus(destination);
        if (!status.failure.empty() && refreshNow() - status.lastAttempt < RefreshPolicy{}.retryAfter) {
            throw std::runtime_error(status.failure);
        }
    }
    const auto disk = reserveSnapshotResource(resources, ResourceKind::disk, snapshotBytes, stop);
    try {
        const auto path = downloadChartPackage(brazilRasterSnapshotUrl, destination, snapshotBytes,
            [&](const fs::path& downloaded) {
                verifyBrazilRasterSnapshot(downloaded, stop);
            }, stop, {}, 300, resources);
        // Promotion only renames the verified file in this locked cache directory.
        rememberSnapshot(snapshotIdentity(path));
        if (respectBackoff) noteRefresh(destination);
        return path;
    } catch (const ResourcePressure&) {
        throw;
    } catch (const std::exception& failure) {
        if (respectBackoff && !stop.stop_requested()) noteRefresh(destination, failure.what());
        throw;
    }
}

auto snapshotSheetMembers(std::string_view chartNumber) {
    return std::ranges::equal_range(snapshotMembers, chartNumber, {}, &SnapshotMember::sheet);
}

fs::path blockPath(const fs::path& cache, const SnapshotBlock& block) {
    return brazilRasterBlockDirectory(cache) / (std::to_string(block.compressedOffset) + ".xz-block");
}

bool blockPresent(const fs::path& path, const SnapshotBlock& block) {
    std::error_code error;
    return fs::is_regular_file(fs::symlink_status(path, error)) && fs::file_size(path, error) == block.compressedBytes;
}

// One independently decodable XZ block can serve several visible sheets.
// A server refusing ranges falls back to the shared whole-archive transfer.
// A damaged or unexpected 206 response must never reach the decoder.
bool downloadBlock(const fs::path& path, const SnapshotBlock& block, const ResourceManager* resources,
                   std::stop_token stop) {
    const auto disk = reserveSnapshotResource(resources, ResourceKind::disk, block.compressedBytes, stop);
    const auto transfer = reserveSnapshotResource(resources, ResourceKind::download, chartPackageDownloadMemoryBytes, stop);
    StagedFile staged(path);
    HttpFetchOptions options;
    options.range = std::to_string(block.compressedOffset) + "-" +
                    std::to_string(block.compressedOffset + block.compressedBytes - 1);
    options.checkPayloadSpace = true;
    HttpFetchResult response;
    try {
        fetchHttps(std::string(brazilRasterSnapshotUrl), staged.path(), block.compressedBytes, stop, options, response);
    } catch (const std::system_error&) {
        throw; // A local write failure cannot be repaired by fetching a larger file.
    } catch (const std::runtime_error&) {
        checkStop(stop);
        if (response.status == 200 || response.status == 416) return false;
        throw;
    }
    checkStop(stop);
    if (response.status == 200 || response.status == 416) return false;
    if (response.status != 206 || response.bytes != block.compressedBytes ||
        !blockPresent(staged.path(), block) || !matchesDigest(staged.path(), block.digest, stop)) {
        throw SnapshotDataError("Brazil raster block does not match its pinned size and SHA-256");
    }
    staged.publish();
    return true;
}

std::ifstream openSnapshotBlock(const fs::path& cache, const SnapshotBlock& block, const ResourceManager* resources,
                                std::stop_token stop, bool offline) {
    auto path = brazilRasterSnapshotPath(cache);
    auto offset = block.compressedOffset;
    if (!hasCachedBrazilRasterSnapshot(cache)) {
        const auto part = blockPath(cache, block);
        if (!offline) fs::create_directories(part.parent_path());
        if (offline && !blockPresent(part, block)) throw std::runtime_error("Brazil raster block is not cached");
        const CacheLock lock(part.string() + ".lock", stop);
        if (blockPresent(part, block) && matchesDigest(part, block.digest, stop)) {
            path = part;
            offset = 0;
        } else if (offline) {
            throw SnapshotDataError("Cached Brazil raster block does not match its pinned SHA-256");
        } else if (!hasCachedBrazilRasterSnapshot(cache)) {
            const auto status = readRefreshStatus(part);
            if (!status.failure.empty() && refreshNow() - status.lastAttempt < RefreshPolicy{}.retryAfter) {
                throw std::runtime_error(status.failure);
            }
            try {
                if (downloadBlock(part, block, resources, stop)) {
                    path = part;
                    offset = 0;
                    noteRefresh(part);
                } else {
                    path = ensureSnapshot(cache, stop, resources, true, false);
                }
            } catch (const ResourcePressure&) {
                throw;
            } catch (const std::exception& failure) {
                if (!stop.stop_requested()) noteRefresh(part, failure.what());
                throw;
            }
        }
    }
    std::ifstream input(path, std::ios::binary);
    if (!input.seekg(static_cast<std::streamoff>(offset))) throw SnapshotDataError("Cannot read " + path.string());
    markCacheEntryUsed(path);
    return input;
}

class SnapshotBlockDecoder {
public:
    SnapshotBlockDecoder() { filters.front().id = LZMA_VLI_UNKNOWN; }
    ~SnapshotBlockDecoder() {
        lzma_end(&stream);
        lzma_filters_free(filters.data(), nullptr);
    }
    SnapshotBlockDecoder(const SnapshotBlockDecoder&) = delete;
    SnapshotBlockDecoder& operator=(const SnapshotBlockDecoder&) = delete;

    std::array<lzma_filter, LZMA_FILTERS_MAX + 1> filters{};
    lzma_stream stream = LZMA_STREAM_INIT;
};

template<class Write>
void readSnapshotBlock(std::ifstream& input, const SnapshotBlock& entry, std::uint64_t prefixBytes, const ResourceManager* resources,
        std::stop_token stop, const Write& write) {
    const auto invalid = [] { return SnapshotDataError("Invalid XZ block in Brazil raster snapshot"); };
    std::array<std::uint8_t, LZMA_BLOCK_HEADER_SIZE_MAX> header{};
    if (!input.read(reinterpret_cast<char*>(header.data()), 1) || !header.front()) throw invalid();
    lzma_block block{};
    block.check = LZMA_CHECK_CRC64;
    block.header_size = lzma_block_header_size_decode(header.front());
    if (block.header_size >= entry.compressedBytes ||
        !input.read(reinterpret_cast<char*>(header.data() + 1), block.header_size - 1)) throw invalid();
    ResourceReservation reservation;
    SnapshotBlockDecoder decoder;
    block.filters = decoder.filters.data();
    if (lzma_block_header_decode(&block, nullptr, header.data()) != LZMA_OK ||
        (block.uncompressed_size != LZMA_VLI_UNKNOWN && block.uncompressed_size != entry.size)) throw invalid();
    block.uncompressed_size = entry.size;
    const auto memory = lzma_raw_decoder_memusage(block.filters);
    if (memory > (32ULL << 20)) throw invalid();
    std::array<std::uint8_t, 64 * 1024> source{}, expanded{};
    reservation = reserveSnapshotResource(resources, ResourceKind::decompression,
        memory + source.size() + expanded.size(), stop);
    auto& stream = decoder.stream;
    if (lzma_block_decoder(&stream, &block) != LZMA_OK) throw invalid();
    auto remaining = entry.compressedBytes - block.header_size;
    for (;;) {
        checkStop(stop);
        if (stream.avail_in == 0 && remaining) {
            const auto count = std::min<std::uint64_t>(remaining, source.size());
            if (!input.read(reinterpret_cast<char*>(source.data()), count)) throw invalid();
            stream.next_in = source.data();
            stream.avail_in = count;
            remaining -= count;
        }
        stream.next_out = expanded.data();
        const auto outputCapacity = prefixBytes < entry.size
            ? std::min<std::uint64_t>(expanded.size(), prefixBytes - stream.total_out) : expanded.size();
        stream.avail_out = outputCapacity;
        const auto offset = entry.offset + stream.total_out;
        const auto previousInput = stream.total_in;
        const auto status = lzma_code(&stream, LZMA_RUN);
        const auto size = outputCapacity - stream.avail_out;
        if ((status != LZMA_OK && status != LZMA_STREAM_END) || stream.total_out > entry.size) throw invalid();
        if (size) write(offset, reinterpret_cast<const char*>(expanded.data()), size);
        if (status == LZMA_STREAM_END) {
            if (remaining || stream.avail_in || stream.total_out != entry.size) throw invalid();
            return;
        }
        // Truncated prefixes lack an XZ footer. Each selected member is checked
        // against its pinned SHA-256 before the staged sheet can be installed.
        if (stream.total_out == prefixBytes && prefixBytes < entry.size) return;
        if (!size && previousInput == stream.total_in) throw invalid();
    }
}

// Full CLI imports stream all XZ blocks into libarchive's TAR reader. liblzma
// reduces the number of concurrent blocks within the memory cap, and has no
// competing workers when the viewport asks for an individual sheet.
class SnapshotTarInput {
public:
    SnapshotTarInput(const fs::path& path, const ResourceManager* resources, std::stop_token stop)
        : file_(path, std::ios::binary), stop_(stop) {
        if (!file_) throw std::runtime_error("Cannot read " + path.string());
        constexpr std::size_t singleWorker = 16ULL << 20;
        constexpr std::size_t defaultBudget = 128ULL << 20;
        constexpr std::array<std::size_t, 4> budgets{192ULL << 20, defaultBudget, 96ULL << 20, singleWorker};
        const auto threads = std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
        lzma_mt options{};
        options.flags = LZMA_CONCATENATED | LZMA_TELL_NO_CHECK | LZMA_TELL_UNSUPPORTED_CHECK;
        options.threads = 1;
        options.timeout = 50;
        for (const auto bytes : budgets) {
            if ((threads == 1 && bytes > singleWorker) || (!resources && bytes > defaultBudget)) continue;
            if (resources) {
                auto reservation = resources->tryReserve(ResourceKind::decompression, bytes);
                if (!reservation) continue;
                memory_ = std::move(*reservation);
            }
            options.threads = bytes > singleWorker ? threads : 1u;
            options.memlimit_threading = options.memlimit_stop = bytes - bufferIn_.size() - bufferOut_.size();
            break;
        }
        checkStop(stop_);
        if (!options.memlimit_stop) throw ResourcePressure("Brazil raster extraction exceeds the memory budget");
        if (lzma_stream_decoder_mt(&stream_, &options) != LZMA_OK) {
            lzma_end(&stream_);
            throw std::runtime_error("Cannot initialize Brazil raster XZ decoder");
        }
    }
    ~SnapshotTarInput() { lzma_end(&stream_); }
    SnapshotTarInput(const SnapshotTarInput&) = delete;
    SnapshotTarInput& operator=(const SnapshotTarInput&) = delete;

    static la_ssize_t read(archive* reader, void* opaque, const void** output) {
        return static_cast<SnapshotTarInput*>(opaque)->read(reader, output);
    }

    void finish(archive* reader) {
        while (!ended_) {
            const void* discarded{};
            if (read(reader, &discarded) < 0) throw archiveError(reader, "Cannot finish Brazil raster XZ stream");
        }
    }

private:
    la_ssize_t read(archive* reader, const void** output) {
        if (ended_) return 0;
        stream_.next_out = bufferOut_.data();
        stream_.avail_out = bufferOut_.size();
        do {
            if (stop_.stop_requested()) {
                archive_set_error(reader, ECANCELED, "Brazil raster XZ decompression canceled");
                return -1;
            }
            if (stream_.avail_in == 0 && !file_.eof()) {
                file_.read(reinterpret_cast<char*>(bufferIn_.data()), bufferIn_.size());
                if (file_.bad() || (file_.fail() && !file_.eof())) {
                    archive_set_error(reader, EIO, "Cannot read Brazil raster XZ bytes");
                    return -1;
                }
                stream_.next_in = bufferIn_.data();
                stream_.avail_in = static_cast<std::size_t>(file_.gcount());
            }
            const auto result = lzma_code(&stream_, file_.eof() ? LZMA_FINISH : LZMA_RUN);
            if (result != LZMA_OK && result != LZMA_STREAM_END) {
                archive_set_error(reader, EINVAL, "Invalid, truncated or unsupported Brazil raster XZ stream (%d)", result);
                return -1;
            }
            ended_ = result == LZMA_STREAM_END;
        } while (!ended_ && stream_.avail_out == bufferOut_.size());

        constexpr auto maxTarBytes = maxExpandedSnapshotBytes + maxChartArchiveEntries * 1024;
        if (stream_.total_out > maxTarBytes) {
            archive_set_error(reader, EFBIG, "Brazil raster TAR exceeds the expanded archive size limit");
            return -1;
        }
        *output = bufferOut_.data();
        return static_cast<la_ssize_t>(bufferOut_.size() - stream_.avail_out);
    }

    std::ifstream file_;
    std::stop_token stop_;
    ResourceReservation memory_;
    lzma_stream stream_ = LZMA_STREAM_INIT;
    std::array<std::uint8_t, 64 * 1024> bufferIn_, bufferOut_;
    bool ended_{};
};

void readArchiveMember(archive* reader, std::uint64_t expectedBytes, const fs::path& destination,
                       std::stop_token stop) {
    fs::create_directories(destination.parent_path());
    std::ofstream output(destination, std::ios::binary);
    if (!output) throw std::runtime_error("Cannot stage " + destination.string());
    std::array<char, 64 * 1024> buffer{};
    for (;;) {
        checkStop(stop);
        const auto size = archive_read_data(reader, buffer.data(), buffer.size());
        if (size < 0) throw archiveError(reader, "Cannot decode a Brazil raster archive member");
        if (size == 0) break;
        if (static_cast<std::uint64_t>(size) > expectedBytes) {
            throw std::runtime_error("Brazil raster archive member exceeds its declared size");
        }
        expectedBytes -= static_cast<std::uint64_t>(size);
        if (!output.write(buffer.data(), size)) {
            throw std::runtime_error("Cannot write " + destination.string());
        }
    }
    if (expectedBytes != 0) throw std::runtime_error("Truncated Brazil raster archive member");
    output.close();
    if (!output) throw std::runtime_error("Cannot finish " + destination.string());
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string_view field(std::string_view record, std::string_view key) {
    while (!record.empty()) {
        const auto comma = record.find(',');
        const auto item = trim(record.substr(0, comma));
        if (item.starts_with(key)) return trim(item.substr(key.size()));
        if (comma == record.npos) break;
        record.remove_prefix(comma + 1);
    }
    return {};
}

std::string chartNumber(std::string_view value) {
    auto id = uppercase(trim(value));
    const auto international = id.find("(INT");
    if (international != id.npos && id.ends_with(')')) id = trim(std::string_view(id).substr(0, international));
    if (id.empty() || id.size() > 32 || id.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-_") != id.npos) {
        return {};
    }
    return id;
}

template<class Visit>
void visitHeader(const fs::path& path, std::stop_token stop, const Visit& visit) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + path.string());
    std::string header;
    std::array<char, 4096> chunk{};
    while (header.size() < maxHeaderBytes && (input.read(chunk.data(), chunk.size()) || input.gcount() > 0)) {
        checkStop(stop);
        const auto data = std::string_view(chunk.data(), static_cast<std::size_t>(input.gcount()));
        const auto end = data.find('\x1a');
        header += data.substr(0, end);
        if (end != data.npos) break;
    }
    if (input.bad()) throw std::runtime_error("Cannot read " + path.string());

    std::string record;
    for (auto remaining = std::string_view(header); !remaining.empty();) {
        const auto newline = remaining.find_first_of("\r\n");
        const auto line = remaining.substr(0, newline);
        if (line.starts_with(' ') || line.starts_with('\t')) {
            record += ',';
            record += trim(line);
        } else {
            visit(record);
            record = trim(line);
        }
        if (newline == remaining.npos) break;
        const bool crlf = remaining[newline] == '\r' && newline + 1 < remaining.size() &&
            remaining[newline + 1] == '\n';
        remaining.remove_prefix(newline + (crlf ? 2 : 1));
    }
    visit(record);
}

struct FolderSheets {
    std::map<std::string, std::vector<fs::path>> sheets;
    // An empty mapped value marks an alias claimed by multiple charts.
    std::map<std::string, std::string> panelAliases;
};

void addDescriptor(FolderSheets& folder, const fs::path& path, std::stop_token stop) {
    std::string id;
    std::vector<std::string> aliases;
    visitHeader(path, stop, [&](std::string_view record) {
        if (record.starts_with("CHT/")) id = chartNumber(field(record.substr(4), "NU="));
        if (record.size() < 4 || record[0] != 'K' || record[1] < '0' || record[1] > '9' ||
            record[2] < '0' || record[2] > '9' || record[3] != '/') return;
        const auto number = field(record.substr(4), "NU=");
        const auto filename = field(record.substr(4), "FN=");
        if (!number.empty()) aliases.push_back(uppercase(number));
        if (!filename.empty()) aliases.push_back(uppercase(fs::path(filename).stem().string()));
    });
    const auto stem = path.stem().string();
    // Atlas identifiers are shared by different sheets in the archive.
    if (id.empty() || id.starts_with("ATLAS")) id = chartNumber(stem);
    if (id.empty()) throw std::runtime_error("Cannot identify Brazil raster descriptor " + path.string());
    folder.sheets[id].push_back(path);
    aliases.push_back(uppercase(stem));
    for (const auto& alias : aliases) {
        auto [entry, inserted] = folder.panelAliases.try_emplace(alias, id);
        if (!inserted && entry->second != id) entry->second.clear();
    }
}

std::string panelChartNumber(const FolderSheets& folder, const fs::path& path, std::stop_token stop) {
    const auto numberForAlias = [&](std::string_view value) -> std::string {
        const auto alias = folder.panelAliases.find(uppercase(value));
        return alias == folder.panelAliases.end() ? std::string{} : alias->second;
    };
    const auto stem = path.stem().string();
    if (auto id = numberForAlias(stem); !id.empty()) return id;
    // Some descriptors omit insets. Match the panel number suffix to the sheet
    // descriptor in the same directory before interpreting a loose KAP alone.
    if (stem.size() > 2 && stem.find_first_not_of("0123456789", stem.size() - 2) == stem.npos) {
        auto id = chartNumber(std::string_view(stem).substr(0, stem.size() - 2));
        if (!id.empty() && (folder.sheets.contains(id) || id == chartNumber(path.parent_path().filename().string()))) {
            return id;
        }
    }
    std::string number;
    visitHeader(path, stop, [&](std::string_view record) {
        if (record.starts_with("BSB/")) number = field(record.substr(4), "NU=");
    });
    if (auto id = numberForAlias(number); !id.empty()) return id;
    if (auto id = chartNumber(number); !id.empty() && !id.starts_with("ATLAS")) return id;
    return chartNumber(stem);
}

} // namespace

fs::path brazilRasterSnapshotPath(const fs::path& cacheDirectory) {
    return cacheDirectory / "providers" / "brasil" / "snapshots" / "br_rnc-20251113.tar.xz";
}

fs::path brazilRasterBlockDirectory(const fs::path& cacheDirectory) {
    return brazilRasterSnapshotPath(cacheDirectory).string() + ".blocks";
}

bool hasCachedBrazilRasterSnapshot(const fs::path& cacheDirectory) {
    return snapshotIdentity(brazilRasterSnapshotPath(cacheDirectory)).has_value();
}

void verifyBrazilRasterSnapshot(const fs::path& archive, std::stop_token stop) {
    if (!matchesSnapshot(archive, stop)) {
        throw std::runtime_error("Brazil raster archive does not match the pinned SHA-256");
    }
}

fs::path downloadBrazilRasterSnapshot(const fs::path& cacheDirectory, std::stop_token stop,
        const ResourceManager* resources) {
    return ensureSnapshot(cacheDirectory, stop, resources, false, false);
}

std::uint64_t brazilRasterSnapshotSheetBytes(std::string_view chartNumber) {
    std::uint64_t total{};
    for (const auto& member : snapshotSheetMembers(chartNumber)) total += member.size;
    return total;
}

BrazilRasterAvailability::BrazilRasterAvailability(const fs::path& cache)
    : full_(hasCachedBrazilRasterSnapshot(cache)) {
    static_assert(std::size(snapshotBlocks) <= 32);
    std::error_code error;
    if (full_ || !fs::is_directory(brazilRasterBlockDirectory(cache), error)) return;
    for (std::size_t i = 0; i < std::size(snapshotBlocks); ++i) {
        const auto& block = snapshotBlocks[i];
        if (blockPresent(blockPath(cache, block), block)) blocks_ |= 1U << i;
    }
}

bool BrazilRasterAvailability::contains(std::string_view chartNumber) const {
    const auto members = snapshotSheetMembers(chartNumber);
    if (members.empty() || !any()) return false;
    if (full_) return true;
    for (std::size_t i = 0; i < std::size(snapshotBlocks); ++i) {
        if (blocks_ & (1U << i)) continue;
        const auto& block = snapshotBlocks[i];
        if (std::ranges::any_of(members, [&](const auto& member) {
            return member.offset < block.offset + block.size && member.offset + member.size > block.offset;
        })) return false;
    }
    return true;
}

static BrazilRasterSheetInputs readSnapshotSheet(const fs::path& cache, const fs::path& staging,
        std::string_view chartNumber, std::span<const SnapshotMember* const> selected,
        const ResourceManager* resources, std::stop_token stop, bool offline) {
    BrazilRasterSheetInputs sheet{std::string(chartNumber), {}};
    const Digest digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    std::size_t next{};
    std::uint64_t written{};
    std::ofstream output;
    const auto write = [&](std::uint64_t offset, const char* bytes, std::size_t size) {
        while (next < selected.size()) {
            const auto& member = *selected[next];
            const auto begin = std::max(offset, member.offset);
            const auto end = std::min(offset + size, member.offset + member.size);
            if (end <= begin) break;
            if (begin != member.offset + written) throw SnapshotDataError("Missing Brazil raster member bytes");
            if (!output.is_open()) {
                const auto safe = chartArchiveMemberPath(member.path);
                if (!safe || !chartFile(*safe)) throw std::runtime_error("Invalid Brazil raster snapshot member");
                const auto destination = staging / *safe;
                fs::create_directories(destination.parent_path());
                output.open(destination, std::ios::binary);
                if (!output) throw std::runtime_error("Cannot stage " + destination.string());
                if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
                    throw std::runtime_error("Cannot initialize Brazil raster member digest");
                }
                sheet.files.push_back(destination);
            }
            if (!output.write(bytes + (begin - offset), end - begin)) {
                throw std::runtime_error("Cannot write " + sheet.files.back().string());
            }
            if (EVP_DigestUpdate(digest.get(), bytes + (begin - offset), end - begin) != 1) {
                throw std::runtime_error("Cannot hash Brazil raster member");
            }
            written += end - begin;
            if (written < member.size) break;
            if (!digestMatches(digest.get(), member.digest)) {
                throw SnapshotDataError("Brazil raster snapshot member does not match its pinned SHA-256: " +
                                        std::string(member.path));
            }
            output.close();
            if (!output) throw std::runtime_error("Cannot finish " + sheet.files.back().string());
            written = 0;
            ++next;
        }
    };
    for (const auto& block : snapshotBlocks) {
        if (next == selected.size()) break;
        const auto blockEnd = block.offset + block.size;
        auto requiredEnd = block.offset;
        for (const auto* member : selected.subspan(next)) {
            if (member->offset >= blockEnd) break;
            requiredEnd = std::max(requiredEnd, std::min(blockEnd, member->offset + member->size));
        }
        if (requiredEnd > block.offset) {
            auto input = openSnapshotBlock(cache, block, resources, stop, offline);
            readSnapshotBlock(input, block, requiredEnd - block.offset, resources, stop, write);
        }
    }
    if (next != selected.size()) throw SnapshotDataError("Incomplete Brazil raster snapshot sheet " + sheet.chartNumber);
    return sheet;
}

BrazilRasterSheetInputs extractBrazilRasterSnapshotSheet(const fs::path& cacheDirectory, const fs::path& staging,
        std::string_view chartNumber, const ResourceManager* resources, std::stop_token stop, bool offline) {
    const auto matches = snapshotSheetMembers(chartNumber);
    if (matches.empty()) throw std::runtime_error("Brazil raster snapshot has no sheet " + std::string(chartNumber));
    std::vector<const SnapshotMember*> selected;
    for (const auto& member : matches) selected.push_back(&member);
    std::ranges::sort(selected, {}, &SnapshotMember::offset);

    const bool cached = hasCachedBrazilRasterSnapshot(cacheDirectory);
    if (!fs::create_directory(staging)) throw std::runtime_error("Brazil raster staging directory already exists");
    try {
        return readSnapshotSheet(cacheDirectory, staging, chartNumber, selected, resources, stop, offline);
    } catch (const SnapshotDataError&) {
        if (offline || !cached || stop.stop_requested()) throw;
        rememberSnapshot({});
        ensureSnapshot(cacheDirectory, stop, resources, true, false);
        fs::remove_all(staging);
        fs::create_directory(staging);
        return readSnapshotSheet(cacheDirectory, staging, chartNumber, selected, resources, stop, true);
    }
}

void extractBrazilRasterSnapshot(const fs::path& package, const fs::path& staging, std::stop_token stop,
        const ResourceManager* resources) {
    checkStop(stop);
    if (!fs::is_regular_file(fs::symlink_status(package)) || fs::file_size(package) > maxSnapshotBytes) {
        throw std::runtime_error("Expected a Brazil raster archive of at most 256 MiB: " + package.string());
    }
    SnapshotTarInput input(package, resources, stop);
    auto disk = reserveSnapshotResource(resources, ResourceKind::disk, 0, stop);
    const ArchiveReader reader(archive_read_new(), archive_read_free);
    if (!reader) throw std::runtime_error("Cannot allocate a Brazil raster archive reader");
    if (archive_read_support_format_tar(reader.get()) != ARCHIVE_OK ||
        archive_read_open(reader.get(), &input, nullptr, SnapshotTarInput::read, nullptr) != ARCHIVE_OK) {
        throw archiveError(reader.get(), "Cannot open the Brazil raster tar.xz archive");
    }
    if (!fs::create_directory(staging)) throw std::runtime_error("Brazil raster staging directory already exists");

    std::set<fs::path> written;
    std::size_t count{};
    std::uint64_t expandedBytes{};
    archive_entry* entry{};
    for (;;) {
        checkStop(stop);
        const auto status = archive_read_next_header(reader.get(), &entry);
        if (status == ARCHIVE_EOF) break;
        if (status != ARCHIVE_OK) throw archiveError(reader.get(), "Cannot read the Brazil raster archive");
        if (++count > maxChartArchiveEntries) throw std::runtime_error("Brazil raster archive has too many members");
        const auto kind = archive_entry_filetype(entry);
        const auto* raw = archive_entry_pathname(entry);
        const auto name = raw ? std::string_view(raw) : std::string_view{};
        const auto member = chartArchiveMemberPath(name);
        const bool rootDirectory = kind == AE_IFDIR && (name == "." || name == "./");
        if ((!member && !rootDirectory) || archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
            archive_entry_sparse_count(entry) || (kind != AE_IFDIR && kind != AE_IFREG)) {
            throw std::runtime_error("Unsafe Brazil raster archive member: " + std::string(name));
        }
        if (kind == AE_IFDIR) continue;
        const auto size = archive_entry_size(entry);
        if (!archive_entry_size_is_set(entry) || size < 0 ||
            static_cast<std::uint64_t>(size) > maxExpandedSnapshotBytes - expandedBytes) {
            throw std::runtime_error("Brazil raster archive exceeds its expanded size limit");
        }
        expandedBytes += static_cast<std::uint64_t>(size);
        if (!chartFile(*member)) {
            if (archive_read_data_skip(reader.get()) != ARCHIVE_OK) {
                throw archiveError(reader.get(), "Cannot skip Brazil raster archive member");
            }
            continue;
        }
        if (!size || !written.insert(*member).second) {
            throw std::runtime_error("Empty or repeated Brazil raster archive member: " + member->string());
        }
        if (resources && !disk.tryGrow(static_cast<std::size_t>(size))) {
            throw ResourcePressure("Brazil raster extraction exceeds the available disk budget");
        }
        readArchiveMember(reader.get(), static_cast<std::uint64_t>(size), staging / *member, stop);
    }
    input.finish(reader.get());
    if (written.empty()) throw std::runtime_error("Brazil raster archive contains no BSB or KAP files");
}

std::vector<BrazilRasterSheetInputs> discoverBrazilRasterSheets(const fs::path& folder, std::stop_token stop) {
    const auto root = fs::canonical(folder);
    if (!fs::is_directory(root)) throw std::runtime_error("Expected a Brazil raster chart directory: " + root.string());
    std::map<fs::path, FolderSheets> directories;
    std::vector<fs::path> panels;
    for (const auto& file : fs::recursive_directory_iterator(root)) {
        checkStop(stop);
        const auto& path = file.path();
        if (!chartFile(path) || !fs::is_regular_file(file.symlink_status())) continue;
        if (uppercase(path.extension().string()) == ".BSB") {
            addDescriptor(directories[path.parent_path()], path, stop);
        } else {
            panels.push_back(path);
        }
    }
    std::map<std::pair<fs::path, std::string>, std::vector<fs::path>> groups;
    for (const auto& path : panels) {
        checkStop(stop);
        auto& directory = directories[path.parent_path()];
        auto id = panelChartNumber(directory, path, stop);
        if (id.empty()) throw std::runtime_error("Cannot identify Brazil raster panel " + path.string());
        groups[{path.parent_path(), std::move(id)}].push_back(path);
    }
    if (groups.empty()) throw std::runtime_error("No KAP panels in " + root.string());

    std::vector<BrazilRasterSheetInputs> result;
    result.reserve(groups.size());
    for (auto& [sheet, files] : groups) {
        const auto& [directory, id] = sheet;
        const auto& descriptors = directories.at(directory).sheets;
        if (const auto found = descriptors.find(id); found != descriptors.end()) {
            files.insert(files.end(), found->second.begin(), found->second.end());
        }
        std::ranges::sort(files);
        result.push_back({id, std::move(files)});
    }
    return result;
}

} // namespace chart
