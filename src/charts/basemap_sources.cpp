/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "charts/basemap_sources.hpp"
#include "charts/basemap_mesh.hpp"

#include "downloader/catalogue_xml.hpp"
#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "scheduler/resource_manager.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "cache/source_fingerprint.hpp"
#include "util/gdal_registration.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <cpl_json.h>
#include <gdal_priv.h>
#include <lzma.h>
#include <ogrsf_frmts.h>
#include <openssl/evp.h>

#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <exception>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::array<std::string_view, 5> levelNames{"crude", "low", "medium", "high", "full"};
constexpr std::array<std::string_view, 5> catalogueIds{"basemap_c", "basemap_l", "basemap_i", "basemap_h", "basemap_f"};
constexpr std::array<std::string_view, 5> components{".shp", ".shx", ".dbf", ".prj", ".cpg"};
constexpr std::string_view catalogueUrl = "https://raw.githubusercontent.com/chartcatalogs/catalogs/master/OSMSHP_Catalog.xml";
constexpr std::string_view releasePrefix = "https://github.com/chartcatalogs/shapefiles/releases/download/";
constexpr const char* attribution = "© OpenStreetMap contributors";
constexpr const char* license = "ODbL-1.0";
constexpr std::uint64_t catalogueLimit = 256ULL << 10;
constexpr std::uint64_t archiveLimit = 1ULL << 30;
constexpr std::uint64_t sourceLimit = 3ULL << 30;
constexpr std::uint64_t xzMemoryLimit = 70ULL << 20;
constexpr std::size_t bufferSize = 128ULL << 10;
constexpr std::uint64_t extractionMemory = xzMemoryLimit + 4 * bufferSize;

struct FileInfo {
    std::string extension, sha256;
    std::uint64_t size{};
    fs::file_time_type modified{};
};

// The file clock has a different epoch and resolution on each platform.
// Store nanoseconds since the Unix epoch, which read the same everywhere.
std::int64_t portableTime(fs::file_time_type time) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::clock_cast<std::chrono::system_clock>(time).time_since_epoch()).count();
}

fs::file_time_type fileTime(std::int64_t nanoseconds) {
    const std::chrono::sys_time<std::chrono::nanoseconds> time{std::chrono::nanoseconds(nanoseconds)};
    return std::chrono::time_point_cast<fs::file_time_type::duration>(
        std::chrono::clock_cast<fs::file_time_type::clock>(time));
}

struct SourceRecord {
    BasemapSource source;
    std::string stem, url, timestamp;
    std::vector<FileInfo> files;
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Basemap operation canceled");
}

bool safeVersion(std::string_view version) {
    return !version.empty() && version.size() <= 64 && version != "." && version != ".." &&
        std::ranges::all_of(version, [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                c == '-' || c == '_' || c == '.';
        });
}

std::string officialStem(BasemapResolution resolution) {
    return resolution == BasemapResolution::crude ? "basemap_crude_10x10" :
        "basemap_" + std::string(basemapResolutionName(resolution));
}

bool recognizedStem(BasemapResolution resolution, std::string_view stem) {
    return stem == officialStem(resolution) || (resolution == BasemapResolution::crude && stem == "basemap_crude");
}

std::string readXmlString(xmlTextReaderPtr reader) {
    const auto deleter = [](xmlChar* value) { xmlFree(value); };
    const std::unique_ptr<xmlChar, decltype(deleter)> value(xmlTextReaderReadString(reader), deleter);
    auto result = catalogueXmlString(value.get());
    const auto start = result.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return {};
    return std::string(result.substr(start, result.find_last_not_of(" \t\r\n") - start + 1));
}

std::string releaseVersion(BasemapResolution resolution, std::string_view url) {
    if (!url.starts_with(releasePrefix)) throw std::runtime_error("Unexpected OSM basemap release URL");
    url.remove_prefix(releasePrefix.size());
    const auto slash = url.find('/');
    const auto version = url.substr(0, slash);
    const auto expected = "basemap_" + std::string(basemapResolutionName(resolution)) + ".tar.xz";
    if (slash == std::string_view::npos || !safeVersion(version) || url.substr(slash + 1) != expected) {
        throw std::runtime_error("Invalid basemap release version or archive name");
    }
    return std::string(version);
}

bool validTimestamp(std::string_view timestamp) {
    if (timestamp.size() != 20 || timestamp[4] != '-' || timestamp[7] != '-' || timestamp[10] != 'T' ||
        timestamp[13] != ':' || timestamp[16] != ':' || timestamp[19] != 'Z') return false;
    const auto number = [&](std::size_t offset, std::size_t count) {
        unsigned result{};
        for (const auto c : timestamp.substr(offset, count)) {
            if (c < '0' || c > '9') return std::numeric_limits<unsigned>::max();
            result = result * 10 + static_cast<unsigned>(c - '0');
        }
        return result;
    };
    const auto year = number(0, 4);
    const auto month = number(5, 2);
    const auto day = number(8, 2);
    return year <= 9999 && month <= 12 && day <= 31 &&
        std::chrono::year_month_day(std::chrono::year(static_cast<int>(year)), std::chrono::month(month),
                                    std::chrono::day(day)).ok() &&
        number(11, 2) < 24 && number(14, 2) < 60 && number(17, 2) <= 60;
}

class Sha256 {
public:
    Sha256() {
        if (!digest_ || EVP_DigestInit_ex(digest_.get(), EVP_sha256(), nullptr) != 1) {
            throw std::runtime_error("Cannot initialize basemap source hash");
        }
    }
    void update(std::string_view bytes) {
        if (EVP_DigestUpdate(digest_.get(), bytes.data(), bytes.size()) != 1) {
            throw std::runtime_error("Cannot hash basemap source");
        }
    }
    std::string finish() {
        std::array<unsigned char, 32> hash{};
        unsigned length{};
        if (EVP_DigestFinal_ex(digest_.get(), hash.data(), &length) != 1 || length != hash.size()) {
            throw std::runtime_error("Cannot finish basemap source hash");
        }
        constexpr char hex[] = "0123456789abcdef";
        std::string result;
        result.reserve(hash.size() * 2);
        for (const auto byte : hash) {
            result += hex[byte >> 4];
            result += hex[byte & 15];
        }
        return result;
    }
private:
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest_{EVP_MD_CTX_new(), EVP_MD_CTX_free};
};

std::string fingerprint(const std::vector<FileInfo>& files, bool wrapAntimeridian) {
    Sha256 hash;
    if (wrapAntimeridian) hash.update("wrap-unsplit-antimeridian\n");
    for (const auto& file : files) {
        hash.update(file.extension + ":" + std::to_string(file.size) + ":" + file.sha256 + "\n");
    }
    return hash.finish();
}

ResourceReservation reserve(const ResourceManager* resources, ResourceKind kind, std::uint64_t bytes) {
    if (!resources) return {};
    if (bytes <= std::numeric_limits<std::size_t>::max()) {
        if (auto held = resources->tryReserve(kind, static_cast<std::size_t>(bytes))) return std::move(*held);
    }
    throw ResourcePressure("Basemap source installation exceeds its resource budget");
}

int syncDescriptor(int descriptor) {
    int result;
    do { result = chart::platform::fsync(descriptor); } while (result != 0 && errno == EINTR);
    return result == 0 ? 0 : errno;
}

void syncPath(const fs::path& path) {
    const int descriptor = chart::platform::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (descriptor < 0) throw std::system_error(errno, std::generic_category(), "Open " + path.string());
    const int error = syncDescriptor(descriptor);
    chart::platform::close(descriptor);
    if (error != 0) throw std::system_error(error, std::generic_category(), "Sync " + path.string());
}

template<class Work>
auto measureArchive(Clock::duration* elapsed, Work work) {
    struct Timer {
        Clock::duration& elapsed;
        Clock::time_point started{Clock::now()};
        ~Timer() { elapsed += Clock::now() - started; }
    };
    if (!elapsed) return work();
    const Timer timer{*elapsed};
    return work();
}

class SourceStage {
public:
    explicit SourceStage(fs::path path) : path_(std::move(path)) {
        // All writers hold the basemap operation lock. A previous process may
        // have stopped while filling staging, so start with an empty directory.
        fs::remove_all(path_);
        fs::create_directories(path_);
    }
    ~SourceStage() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

private:
    fs::path path_;
};

struct XzRange {
    std::uint64_t offset, bytes, expanded;
};

constexpr auto expandedLimit = sourceLimit + (1ULL << 20);

// The OpenCPN archives concatenate independent XZ streams. Their block
// headers omit sizes, so the standard threaded decoder cannot split them.
// Use liblzma's verified indexes, never a scan for magic bytes. An absent,
// oversized or unsupported index leaves the regular streaming path intact.
std::vector<XzRange> streamRanges(const fs::path& package, std::uint64_t size, std::stop_token stop) {
    std::ifstream file(package, std::ios::binary);
    lzma_stream stream = LZMA_STREAM_INIT;
    const std::unique_ptr<lzma_stream, decltype(&lzma_end)> cleanup(&stream, lzma_end);
    lzma_index* index{};
    if (lzma_file_info_decoder(&stream, &index, 512U << 10, size) != LZMA_OK) return {};
    std::array<std::uint8_t, 16U << 10> buffer;
    for (;;) {
        checkStop(stop);
        if (!stream.avail_in) {
            file.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
            if (!file.gcount()) return {};
            stream.next_in = buffer.data();
            stream.avail_in = file.gcount();
        }
        const auto result = lzma_code(&stream, LZMA_RUN);
        if (result == LZMA_STREAM_END) break;
        if (result == LZMA_SEEK_NEEDED) {
            file.clear();
            file.seekg(static_cast<std::streamoff>(stream.seek_pos));
            stream.avail_in = 0;
        } else if (result != LZMA_OK) return {};
    }
    const auto release = [](lzma_index* i) { lzma_index_end(i, nullptr); };
    const std::unique_ptr<lzma_index, decltype(release)> owned(index, release);
    if (lzma_index_stream_count(index) < 2 || lzma_index_stream_count(index) > 64 ||
        lzma_index_uncompressed_size(index) > expandedLimit || lzma_index_file_size(index) != size) return {};
    std::vector<XzRange> ranges;
    lzma_index_iter it;
    lzma_index_iter_init(&it, index);
    while (!lzma_index_iter_next(&it, LZMA_INDEX_ITER_STREAM)) {
        ranges.push_back({it.stream.compressed_offset, it.stream.compressed_size + it.stream.padding,
                          it.stream.uncompressed_size});
    }
    return ranges;
}

struct ArchiveBlock {
    std::array<std::uint8_t, bufferSize> bytes;
    std::size_t size{};
    std::uint64_t compressedBytes{};
    bool ended{};
};

struct ArchiveInput {
    ArchiveInput(const fs::path& path, std::stop_token token, XzRange part, bool profiling)
        : file(path, std::ios::binary), stop(token), range(part), remaining(part.bytes) {
        if (profiling) profile.emplace();
        file.seekg(static_cast<std::streamoff>(range.offset));
        if (!file) throw std::runtime_error("Cannot read basemap archive " + path.string());
        auto flags = LZMA_CONCATENATED | LZMA_TELL_NO_CHECK | LZMA_TELL_UNSUPPORTED_CHECK;
        if (lzma_stream_decoder(&stream, xzMemoryLimit, flags) != LZMA_OK) {
            lzma_end(&stream);
            throw std::runtime_error("Cannot initialize basemap XZ decoder");
        }
    }
    ~ArchiveInput() { lzma_end(&stream); }

    void expand(ArchiveBlock& block, std::stop_token workerStop = {}) {
        stream.next_out = block.bytes.data();
        stream.avail_out = block.bytes.size();
        do {
            checkStop(stop);
            checkStop(workerStop);
            if (stream.avail_in == 0 && remaining) {
                measureArchive(profile ? &profile->readTime : nullptr, [&] {
                    file.read(reinterpret_cast<char*>(compressed.data()),
                              std::min<std::uint64_t>(remaining, compressed.size()));
                });
                if (!file) {
                    throw std::runtime_error("Cannot read basemap XZ bytes");
                }
                remaining -= file.gcount();
                stream.next_in = compressed.data();
                stream.avail_in = static_cast<std::size_t>(file.gcount());
            }
            const auto result = measureArchive(profile ? &profile->decodeTime : nullptr, [&] {
                return lzma_code(&stream, remaining ? LZMA_RUN : LZMA_FINISH);
            });
            if (result != LZMA_OK && result != LZMA_STREAM_END) {
                throw std::runtime_error("Invalid, truncated or unsupported basemap XZ stream (" +
                                         std::to_string(result) + ')');
            }
            block.ended = result == LZMA_STREAM_END;
        } while (!block.ended && stream.avail_out);

        block.size = block.bytes.size() - stream.avail_out;
        if (block.size > range.expanded - decoded) {
            throw std::runtime_error("Basemap archive exceeds the expanded size limit");
        }
        decoded += block.size;
        if (block.ended && (stream.total_in != range.bytes ||
            (range.expanded != expandedLimit && decoded != range.expanded))) {
            throw std::runtime_error("Basemap XZ stream length differs from its index");
        }
        block.compressedBytes = range.offset + stream.total_in;
    }

    std::ifstream file;
    std::stop_token stop;
    XzRange range;
    std::uint64_t remaining;
    std::optional<BasemapArchiveProfile> profile;
    lzma_stream stream = LZMA_STREAM_INIT;
    std::array<std::uint8_t, bufferSize> compressed;
    std::uint64_t decoded{};
};

// Libarchive holds each returned buffer until its next read. Give it an
// ordered, bounded window while the decoder runs alongside the member writer.
class ArchiveReadAhead {
public:
    ArchiveReadAhead(ArchiveInput& input, std::size_t capacity)
        : input_(input), capacity_(capacity), buffers_(std::make_unique_for_overwrite<ArchiveBlock[]>(capacity)),
          worker_([this](std::stop_token stop) { decode(stop); }) {}

    const ArchiveBlock& next() {
        std::unique_lock lock(mutex_);
        released_ = consumed_;
        changed_.notify_all();
        changed_.wait(lock, input_.stop, [&] { return failure_ || consumed_ < produced_; });
        checkStop(input_.stop);
        if (failure_) std::rethrow_exception(failure_);
        return buffers_[consumed_++ % capacity_];
    }

private:
    void decode(std::stop_token stop) {
        try {
            std::unique_lock lock(mutex_);
            for (;;) {
                if (!changed_.wait(lock, stop, [&] { return produced_ - released_ < capacity_; })) return;
                auto& block = buffers_[produced_ % capacity_];
                lock.unlock();
                input_.expand(block, stop);
                lock.lock();
                ++produced_;
                changed_.notify_all();
                if (block.ended) return;
            }
        } catch (...) {
            const std::lock_guard lock(mutex_);
            failure_ = std::current_exception();
            changed_.notify_all();
        }
    }

    ArchiveInput& input_;
    const std::size_t capacity_;
    std::unique_ptr<ArchiveBlock[]> buffers_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::size_t produced_{}, consumed_{}, released_{};
    std::exception_ptr failure_;
    std::jthread worker_;
};

// Only the first stream needs a small hand-off queue. Later streams
// decode ahead into bounded windows and block when full. Reuse each
// window's allowance in rotation, preserving TAR, SHA and write order.
class TarInput {
    struct Stream {
        ArchiveInput input;
        std::size_t capacity;
        std::optional<ArchiveReadAhead> ahead;

        Stream(const fs::path& path, std::stop_token stop, XzRange range, bool profiling, std::size_t blocks)
            : input(path, stop, range, profiling), capacity(blocks) {
            if (!blocks) return;
            try {
                ahead.emplace(input, blocks);
            } catch (const std::bad_alloc&) {
                // A window is optional. Consume this stream on demand.
            } catch (const std::system_error& error) {
                if (error.code() != std::errc::resource_unavailable_try_again) throw;
            }
        }
    };

public:
    TarInput(const fs::path& package, std::uint64_t bytes, std::stop_token stop, BasemapArchiveProfile* profile,
             unsigned jobs, const ResourceManager* resources)
        : package_(package), stop_(stop), profile_(profile) {
        constexpr std::size_t smallWindow = 8;
        constexpr auto windowBytes = smallWindow * sizeof(ArchiveBlock) + bufferSize;
        if (jobs > 1 && resources) {
            memory_ = resources->tryReserve(ResourceKind::decompression, windowBytes);
            if (!memory_) jobs = 1;
        }
        if (memory_ && resources->snapshot().budget.temporaryBytes >= 2 * (extractionMemory + windowBytes)) {
            ranges_ = streamRanges(package, bytes, stop);
        }
        if (ranges_.empty()) ranges_.push_back({0, bytes, expandedLimit});
        start(jobs > 1 ? smallWindow : 0);
        if (profile_) profile_->readAhead = streams_.front().ahead.has_value();
        if (ranges_.size() == 1 || !streams_.front().ahead) return;
        const auto largest = std::ranges::max(ranges_, {}, &XzRange::expanded).expanded;
        constexpr std::size_t maxWindow = (192U << 20) / bufferSize + 1;
        const auto blocks = std::clamp<std::size_t>(largest / bufferSize + 1, smallWindow, maxWindow);
        while (next_ < ranges_.size() && next_ < std::min(jobs, 4U)) {
            const auto usage = resources->snapshot();
            const auto available = usage.budget.temporaryBytes - usage.temporaryBytes;
            if (available < extractionMemory + smallWindow * sizeof(ArchiveBlock)) break;
            const auto capacity = std::min<std::size_t>(blocks, (available - extractionMemory) / sizeof(ArchiveBlock));
            if (!memory_->tryGrow(extractionMemory + capacity * sizeof(ArchiveBlock))) break;
            start(capacity);
            if (!streams_.back().ahead) break;
            if (profile_) ++profile_->decoders;
        }
    }

    const ArchiveBlock& next() {
        for (;;) {
            if (finishedStream_) {
                const auto capacity = streams_.front().capacity;
                streams_.pop_front();
                if (next_ < ranges_.size()) start(capacity);
                finishedStream_ = false;
            }
            auto& stream = streams_.front();
            if (!stream.ahead) stream.input.expand(block_);
            const auto& block = stream.ahead ? stream.ahead->next() : block_;
            compressedBytes = block.compressedBytes;
            if (block.ended) {
                if (profile_) {
                    profile_->readTime += stream.input.profile->readTime;
                    profile_->decodeTime += stream.input.profile->decodeTime;
                }
                finishedStream_ = true;
                ended = streams_.size() == 1 && next_ == ranges_.size();
                // An XZ footer may produce zero bytes. Only the final
                // stream's end is EOF to libarchive.
                if (!block.size && !ended) continue;
            }
            return block;
        }
    }

    std::uint64_t compressedBytes{};
    bool ended{};

private:
    void start(std::size_t blocks) {
        streams_.emplace_back(package_, stop_, ranges_[next_++], profile_ != nullptr, blocks);
    }

    const fs::path& package_;
    std::stop_token stop_;
    BasemapArchiveProfile* profile_;
    std::optional<ResourceReservation> memory_;
    std::vector<XzRange> ranges_;
    std::deque<Stream> streams_;
    std::size_t next_{};
    bool finishedStream_{};
    ArchiveBlock block_;
};

la_ssize_t readTar(archive* reader, void* opaque, const void** output) {
    auto& tar = *static_cast<TarInput*>(opaque);
    if (tar.ended) return 0;
    try {
        const auto& block = tar.next();
        *output = block.bytes.data();
        return static_cast<la_ssize_t>(block.size);
    } catch (const std::exception& error) {
        archive_set_error(reader, EINVAL, "%s", error.what());
        return -1;
    }
}

std::runtime_error archiveError(archive* reader) {
    const char* detail = archive_error_string(reader);
    return std::runtime_error(detail ? std::string("Invalid basemap archive: ") + detail : "Invalid basemap archive");
}

bool isDiskSpaceError(const std::error_code& error) {
    if (error == std::errc::no_space_on_device) return true;
#ifdef EDQUOT
    if (error.default_error_condition() == std::error_condition(EDQUOT, std::generic_category())) return true;
#endif
    return false;
}

std::uintmax_t checkSourceDisk(const fs::path& stage, std::uint64_t size) {
    // Persistent basemaps share the filesystem with the disposable chart
    // cache, but this allocation is outside that cache's pruning quota.
    const auto available = fs::space(stage).available;
    const auto keep = currentJobPriority() == Priority::nearbyChart ? backgroundBasemapFreeBytes : 0;
    if (size + keep > available) {
        throw std::system_error(std::make_error_code(std::errc::no_space_on_device), "Write basemap source staging");
    }
    return available - keep;
}

template<class Read>
FileInfo writeMember(const fs::path& path, std::uint64_t size, std::stop_token stop, Read read,
                     BasemapArchiveProfile* profile = nullptr) {
    if (size == 0) throw std::runtime_error("Empty basemap shapefile component " + path.filename().string());
    const auto failed = [&](std::string_view action) {
        return std::system_error(errno, std::generic_category(), std::string(action) + path.string());
    };
    const auto close = [](std::FILE* handle) { std::fclose(handle); };
    std::unique_ptr<std::FILE, decltype(close)> file(chart::platform::openStream(path, "wb"), close);
    if (!file) throw failed("Cannot open ");
    auto* writeTime = profile ? &profile->writeTime : nullptr;
    auto* hashTime = profile ? &profile->hashTime : nullptr;
    auto hash = measureArchive(hashTime, [] { return Sha256{}; });
    std::array<char, bufferSize> buffer;
    std::uint64_t remaining = size;
    while (remaining > 0) {
        checkStop(stop);
        const auto requested = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), remaining));
        const auto readBytes = read(buffer.data(), requested);
        if (readBytes == 0 || readBytes > requested) throw std::runtime_error("Truncated basemap shapefile component");
        measureArchive(writeTime, [&] {
            if (std::fwrite(buffer.data(), 1, readBytes, file.get()) != readBytes) throw failed("Cannot save ");
        });
        measureArchive(hashTime, [&] { hash.update({buffer.data(), readBytes}); });
        remaining -= readBytes;
    }
    measureArchive(writeTime, [&] {
        if (std::fflush(file.get()) != 0) throw failed("Cannot flush ");
    });
    // Sync the descriptor that wrote the component so Linux can report any
    // delayed writeback errors before the staged directory is published.
    measureArchive(profile ? &profile->syncTime : nullptr, [&] {
        const int error = syncDescriptor(::fileno(file.get()));
        if (error != 0) throw std::system_error(error, std::generic_category(), "Sync " + path.string());
    });
    measureArchive(writeTime, [&] {
        if (std::fclose(file.release()) != 0) throw failed("Cannot close ");
    });
    return {path.extension().string(), measureArchive(hashTime, [&] { return hash.finish(); }),
            size, fs::last_write_time(path)};
}

SourceRecord extractArchive(const fs::path& package, const fs::path& stage, const BasemapCatalogueEntry& entry,
                            std::stop_token stop, const ResourceManager* resources,
                            const BasemapSourceProgressCallback& progress, bool profile, unsigned decodeJobs) {
    const auto archiveBytes = fs::file_size(package);
    if (archiveBytes == 0 || archiveBytes > archiveLimit || !fs::is_regular_file(fs::symlink_status(package))) {
        throw std::runtime_error("Basemap package is not a regular archive within the compressed size limit");
    }
    const auto started = Clock::now();
    auto nextProgress = started + std::chrono::seconds(2);
    if (progress) progress({BasemapSourcePhase::extracting, entry.resolution, 0, archiveBytes});
    const auto memory = reserve(resources, ResourceKind::decompression, extractionMemory);
    std::optional<BasemapArchiveProfile> timings;
    if (profile && progress) timings.emplace();
    TarInput tar(package, archiveBytes, stop, timings ? &*timings : nullptr, decodeJobs, resources);
    const auto report = [&](bool complete = false) {
        if (!progress) return;
        const auto now = Clock::now();
        if (complete || now >= nextProgress) {
            progress({BasemapSourcePhase::extracting, entry.resolution, tar.compressedBytes, archiveBytes,
                      now - started, complete ? timings : std::nullopt});
            nextProgress = now + std::chrono::seconds(2);
        }
    };
    const std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    if (!reader) throw std::runtime_error("Cannot allocate basemap tar reader");
    if (archive_read_support_format_tar(reader.get()) != ARCHIVE_OK ||
        archive_read_open(reader.get(), &tar, nullptr, readTar, nullptr) != ARCHIVE_OK) {
        throw archiveError(reader.get());
    }
    SourceRecord record;
    record.source.resolution = entry.resolution;
    record.source.version = entry.version;
    record.source.archiveBytes = archiveBytes;
    record.url = entry.url;
    record.timestamp = entry.timestamp;
    record.stem = officialStem(entry.resolution);
    std::set<std::string> extracted;
    std::size_t count{};
    for (;;) {
        checkStop(stop);
        archive_entry* member{};
        const auto status = archive_read_next_header(reader.get(), &member);
        if (status == ARCHIVE_EOF) break;
        if (status != ARCHIVE_OK) throw archiveError(reader.get());
        if (++count > 32 || archive_entry_symlink(member) || archive_entry_hardlink(member) ||
            archive_entry_sparse_count(member) > 0 || archive_entry_is_encrypted(member) > 0) {
            throw std::runtime_error("Unsafe basemap archive entry");
        }
        const auto* name = archive_entry_pathname(member);
        if (!name) throw std::runtime_error("Missing basemap archive entry name");
        const auto path = chartArchiveMemberPath(name);
        const auto type = archive_entry_filetype(member);
        if (type == AE_IFDIR && (path || std::string_view(name) == "./" || std::string_view(name) == ".")) continue;
        if (!path || type != AE_IFREG || !archive_entry_size_is_set(member) || archive_entry_size(member) < 0) {
            throw std::runtime_error("Invalid basemap archive member");
        }
        const auto extension = path->extension().string();
        if (!recognizedStem(entry.resolution, path->stem().string()) ||
            std::ranges::find(components, extension) == components.end() || !extracted.insert(extension).second) {
            throw std::runtime_error("Unexpected or duplicate basemap archive member " + path->string());
        }
        const auto size = static_cast<std::uint64_t>(archive_entry_size(member));
        if (size > sourceLimit - record.source.sourceBytes) throw std::runtime_error("Basemap source exceeds its size limit");
        checkSourceDisk(stage, size);
        record.files.push_back(writeMember(stage / (record.stem + extension), size, stop,
            [&](char* bytes, std::size_t requested) {
                const auto actual = archive_read_data(reader.get(), bytes, requested);
                if (actual < 0) throw archiveError(reader.get());
                report();
                return static_cast<std::size_t>(actual);
            }, timings ? &*timings : nullptr));
        record.source.sourceBytes += size;
    }
    // TAR may stop at the first end marker. Check the XZ integrity code, index
    // and footer even if the TAR reader has already seen every shapefile.
    while (!tar.ended) {
        const void* ignored{};
        if (readTar(reader.get(), &tar, &ignored) < 0) throw archiveError(reader.get());
    }
    if (timings) timings->outputBytes = record.source.sourceBytes;
    report(true);
    return record;
}

void validateComponents(const std::vector<FileInfo>& files) {
    for (const auto extension : std::span(components).first(4)) {
        if (std::ranges::find(files, extension, &FileInfo::extension) == files.end()) {
            throw std::runtime_error("Missing basemap shapefile component " + std::string(extension));
        }
    }
}

void validateShapefile(const fs::path& path, std::stop_token stop, const ResourceManager* resources) {
    const auto largest = largestBasemapShapefileRecord(path, stop);
    auto index = path;
    index.replace_extension(".shx");
    const auto memory = reserve(resources, ResourceKind::preparation,
        (4ULL << 20) + fs::file_size(index) + largest * 3);
    registerGdalDrivers();
    const char* drivers[]{"ESRI Shapefile", nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(path).c_str(), GDAL_OF_VECTOR | GDAL_OF_READONLY, drivers, nullptr, nullptr)),
        GDALClose);
    auto* layer = dataset && dataset->GetLayerCount() == 1 ? dataset->GetLayer(0) : nullptr;
    auto* reference = layer ? layer->GetSpatialRef() : nullptr;
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    if (!reference || !reference->IsGeographic() || reference->GetAxesCount() != 2 ||
        !reference->IsSameGeogCS(&wgs84)) {
        throw std::runtime_error("Basemap source is not a geographic WGS 84 shapefile: " + path.string());
    }
    const auto type = wkbFlatten(layer->GetGeomType());
    OGREnvelope bounds;
    if ((type != wkbPolygon && type != wkbMultiPolygon) || layer->GetFeatureCount(false) <= 0 ||
        layer->GetExtent(&bounds, false) != OGRERR_NONE || !std::isfinite(bounds.MinX) ||
        !std::isfinite(bounds.MaxX) || !std::isfinite(bounds.MinY) || !std::isfinite(bounds.MaxY) ||
        bounds.MinX < -180.000001 || bounds.MaxX > 180.000001 ||
        bounds.MinY < -90.000001 || bounds.MaxY > 90.000001) {
        throw std::runtime_error("Basemap source is not a nonempty polygon shapefile within geographic bounds: " +
                                 path.string());
    }
    for (;;) {
        checkStop(stop);
        const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(
            layer->GetNextFeature(), OGRFeature::DestroyFeature);
        if (!feature) break;
        const auto* geometry = feature->GetGeometryRef();
        if (geometry && !geometry->IsEmpty()) {
            const auto geometryType = wkbFlatten(geometry->getGeometryType());
            if (geometryType == wkbPolygon || geometryType == wkbMultiPolygon) return;
        }
    }
    throw std::runtime_error("Basemap source contains no nonempty polygon geometry: " + path.string());
}

fs::path sourceDirectory(const fs::path& root, const SourceRecord& record) {
    return root / "sources" / record.source.version / basemapResolutionName(record.source.resolution) /
        record.source.fingerprint;
}

std::unique_ptr<CacheLock> tryPreparationLock(const fs::path& cacheDir, BasemapResolution resolution) {
    const auto path = basemapPreparationLockPath(cacheDir, resolution);
    fs::create_directories(path.parent_path());
    try {
        return std::make_unique<CacheLock>(path, std::stop_token{}, LOCK_EX | LOCK_NB);
    } catch (const std::system_error& error) {
        if (error.code() != std::errc::operation_would_block) throw;
        return {};
    }
}

// Called while holding operation.lock. Preparation finishes under the reverse
// lock order, so a busy level keeps its old sources until the next maintenance.
void reclaimSupersededSources(const fs::path& cacheDir, const SourceRecord& active, std::stop_token stop) {
    if (stop.stop_requested()) return;
    std::unique_ptr<CacheLock> levelLock;
    try {
        levelLock = tryPreparationLock(cacheDir, active.source.resolution);
    } catch (const std::system_error&) {
        return;
    }
    if (!levelLock) return;
    const auto root = cacheDir / "basemap";
    const auto directory = sourceDirectory(root, active);
    const auto level = basemapResolutionName(active.source.resolution);
    std::error_code versionError;
    auto version = fs::directory_iterator(root / "sources", versionError);
    for (; !versionError && version != fs::directory_iterator() && !stop.stop_requested();
         version.increment(versionError)) {
        const auto name = version->path().filename().string();
        std::error_code error;
        if (name.starts_with('.') || !safeVersion(name) || !fs::is_directory(version->symlink_status(error))) continue;
        const auto tier = version->path() / level;
        if (!fs::is_directory(fs::symlink_status(tier, error))) continue;
        auto generation = fs::directory_iterator(tier, error);
        for (; !error && generation != fs::directory_iterator() && !stop.stop_requested(); generation.increment(error)) {
            std::error_code removeError;
            if (generation->path() != directory && isCacheDigest(generation->path().filename().string()) &&
                fs::is_directory(generation->symlink_status(removeError))) {
                fs::remove_all(generation->path(), removeError);
            }
        }
        // These only remove empty cache-owned directories.
        fs::remove(tier, error);
        fs::remove(version->path(), error);
    }
}

bool sourceMatches(const SourceRecord& record, const fs::path& directory, bool checkModified = true) {
    for (const auto& file : record.files) {
        const auto path = directory / (record.stem + file.extension);
        std::error_code error;
        if (!fs::is_regular_file(fs::symlink_status(path, error)) || fs::file_size(path, error) != file.size || error) {
            return false;
        }
        if (checkModified && (fs::last_write_time(path, error) != file.modified || error)) return false;
    }
    return true;
}

bool verifyExistingSource(SourceRecord& record, const fs::path& directory, std::stop_token stop) {
    if (!sourceMatches(record, directory, false)) return false;
    std::array<char, bufferSize> buffer;
    for (auto& file : record.files) {
        const auto path = directory / (record.stem + file.extension);
        std::ifstream input(path, std::ios::binary);
        if (!input) return false;
        Sha256 hash;
        while (input.read(buffer.data(), buffer.size()) || input.gcount() > 0) {
            checkStop(stop);
            hash.update({buffer.data(), static_cast<std::size_t>(input.gcount())});
        }
        if (input.bad() || !input.eof() || hash.finish() != file.sha256) return false;
        file.modified = fs::last_write_time(path);
    }
    return true;
}

void publishSource(const fs::path& root, const fs::path& stage, SourceRecord& record, std::stop_token stop) {
    std::ranges::sort(record.files, {}, &FileInfo::extension);
    record.source.fingerprint = fingerprint(record.files, record.source.wrapAntimeridian);
    if (record.source.version.empty()) record.source.version = "local-" + record.source.fingerprint.substr(0, 16);
    record.source.attribution = attribution;
    record.source.license = license;
    const auto directory = sourceDirectory(root, record);
    checkStop(stop);
    // A previous process can leave a complete directory without a manifest.
    // Keep it if its files have the same hashes. Only damaged sources are
    // replaced in place, after their replacements pass all validation.
    if (!verifyExistingSource(record, directory, stop)) {
        for (auto& file : record.files) file.modified = fs::last_write_time(stage / (record.stem + file.extension));
        fs::create_directories(directory.parent_path());
        syncPath(stage);
        std::unique_ptr<CacheLock> levelLock;
        if (fs::exists(fs::symlink_status(directory))) {
            levelLock = tryPreparationLock(root.parent_path(), record.source.resolution);
            if (!levelLock) throw std::runtime_error("Cannot replace a damaged basemap source while it is being prepared");
            fs::remove_all(directory);
        }
        fs::rename(stage, directory);
        syncPath(directory.parent_path());
        syncPath(directory.parent_path().parent_path());
        syncPath(root / "sources");
    }
    record.source.shapefile = directory / (record.stem + ".shp");
}

// Copying or unpacking a cache changes modification times. A source whose
// contents still match is kept and reported in `refreshed`, so that a
// caller holding the operation lock can record the new times. `omitted`
// reports an entry that was not accepted, which such a caller keeps by
// leaving the manifest as it is.
std::vector<SourceRecord> readManifest(const fs::path& root, std::stop_token stop, bool* refreshed = nullptr,
                                       bool* omitted = nullptr) {
    if (omitted) *omitted = false;
    const auto manifest = root / "manifest.json";
    std::error_code error;
    if (!fs::is_regular_file(manifest, error)) return {};
    CPLJSONDocument document;
    try {
        const auto data = readWholeFile(manifest, catalogueLimit);
        if (!document.LoadMemory(data.data(), static_cast<int>(data.size()))) return {};
    } catch (const std::exception&) {
        return {};
    }
    const auto json = document.GetRoot();
    if (json.GetInteger("schema") != 1) return {};
    const auto entries = json.GetArray("sources");
    if (entries.Size() > static_cast<int>(levelNames.size())) return {};
    std::vector<SourceRecord> records;
    for (const auto& value : entries) {
        SourceRecord record;
        const auto level = value.GetString("resolution");
        const auto resolution = parseBasemapResolution(level);
        const auto archiveBytes = value.GetLong("archiveBytes", -1);
        record.source.version = value.GetString("version");
        record.source.fingerprint = value.GetString("fingerprint");
        record.source.wrapAntimeridian = value.GetBool("wrapAntimeridian");
        record.stem = value.GetString("stem");
        if (!resolution || level == "all" || !safeVersion(record.source.version) ||
            !isCacheDigest(record.source.fingerprint) || !recognizedStem(*resolution, record.stem) ||
            archiveBytes < 0 || static_cast<std::uint64_t>(archiveBytes) > archiveLimit ||
            std::ranges::any_of(records, [&](const auto& other) { return other.source.resolution == *resolution; })) {
            continue;
        }
        record.source.resolution = *resolution;
        record.source.archiveBytes = static_cast<std::uint64_t>(archiveBytes);
        record.source.attribution = attribution;
        record.source.license = license;
        record.timestamp = value.GetString("timestamp");
        record.url = value.GetString("url");
        const auto files = value.GetArray("files");
        if (files.Size() < 4 || files.Size() > static_cast<int>(components.size())) continue;
        for (const auto& item : files) {
            const auto extension = item.GetString("extension");
            const auto hash = item.GetString("sha256");
            const auto size = item.GetLong("size", -1);
            if (std::ranges::find(components, extension) == components.end() || !isCacheDigest(hash) || size <= 0 ||
                static_cast<std::uint64_t>(size) > sourceLimit - record.source.sourceBytes ||
                std::ranges::find(record.files, extension, &FileInfo::extension) != record.files.end()) break;
            record.source.sourceBytes += static_cast<std::uint64_t>(size);
            record.files.push_back({extension, hash, static_cast<std::uint64_t>(size),
                fileTime(item.GetLong("modifiedNs"))});
        }
        if (record.files.size() != static_cast<std::size_t>(files.Size())) continue;
        try { validateComponents(record.files); } catch (const std::exception&) { continue; }
        std::ranges::sort(record.files, {}, &FileInfo::extension);
        const auto directory = sourceDirectory(root, record);
        if (fingerprint(record.files, record.source.wrapAntimeridian) != record.source.fingerprint) continue;
        if (!sourceMatches(record, directory)) {
            if (!verifyExistingSource(record, directory, stop)) continue;
            if (refreshed) *refreshed = true;
        }
        record.source.shapefile = directory / (record.stem + ".shp");
        records.push_back(std::move(record));
    }
    if (omitted) *omitted = records.size() != static_cast<std::size_t>(entries.Size());
    return records;
}

void publishManifest(const fs::path& root, const std::vector<SourceRecord>& records) {
    CPLJSONObject json;
    json.Add("schema", 1);
    CPLJSONArray sources;
    for (const auto& record : records) {
        CPLJSONObject item;
        item.Add("resolution", std::string(basemapResolutionName(record.source.resolution)));
        item.Add("version", record.source.version);
        item.Add("fingerprint", record.source.fingerprint);
        item.Add("wrapAntimeridian", record.source.wrapAntimeridian);
        item.Add("stem", record.stem);
        item.Add("url", record.url);
        item.Add("timestamp", record.timestamp);
        item.Add("license", record.source.license);
        item.Add("attribution", record.source.attribution);
        item.Add("archiveBytes", static_cast<GInt64>(record.source.archiveBytes));
        item.Add("sourceBytes", static_cast<GInt64>(record.source.sourceBytes));
        CPLJSONArray files;
        for (const auto& file : record.files) {
            CPLJSONObject component;
            component.Add("extension", file.extension);
            component.Add("sha256", file.sha256);
            component.Add("size", static_cast<GInt64>(file.size));
            component.Add("modifiedNs", static_cast<GInt64>(portableTime(file.modified)));
            files.Add(component);
        }
        item.Add("files", files);
        sources.Add(item);
    }
    json.Add("sources", sources);
    const auto formatted = json.Format(CPLJSONObject::PrettyFormat::Pretty);
    publishFile(root / "manifest.json", {std::span(reinterpret_cast<const std::uint8_t*>(formatted.data()),
                                                   formatted.size())}, true);
    syncPath(root);
}

std::vector<BasemapSource> sourcesFromRecords(std::vector<SourceRecord> records) {
    std::ranges::sort(records, {}, [](const auto& record) { return record.source.resolution; });
    std::vector<BasemapSource> result;
    result.reserve(records.size());
    for (auto& record : records) result.push_back(std::move(record.source));
    return result;
}

auto findLevel(std::vector<SourceRecord>& records, BasemapResolution resolution) {
    return std::ranges::find_if(records, [&](const auto& record) { return record.source.resolution == resolution; });
}

std::vector<BasemapCatalogueEntry> getCatalogue(const fs::path& root, bool offline, bool refresh,
                                               std::stop_token stop) {
    const auto saved = root / "catalogue.xml";
    std::vector<BasemapCatalogueEntry> current;
    if (fs::is_regular_file(saved)) {
        try { current = readBasemapCatalogue(saved, stop); } catch (const std::exception&) { checkStop(stop); }
    }
    if (offline) {
        if (current.empty()) throw std::runtime_error("No cached OSM basemap catalogue is available offline");
        return current;
    }
    if (!refresh && !current.empty()) return current;
    StagedFile staged(saved);
    const auto discard = [&] { discardChartDownload(staged.path()); };
    try {
        if (!downloadChartCatalogue(catalogueUrl, staged.path(), catalogueLimit, stop,
                                    current.empty() ? fs::path{} : saved)) return current;
        auto entries = readBasemapCatalogue(staged.path(), stop);
        commitChartDownload(staged.path(), saved);
        return entries;
    } catch (...) {
        discard();
        throw;
    }
}

fs::path sourcePackage(const fs::path& root, const BasemapCatalogueEntry& entry) {
    Sha256 identity;
    identity.update(entry.url);
    identity.update(entry.timestamp);
    return root / "downloads" / basemapResolutionName(entry.resolution) / (identity.finish() + ".tar.xz");
}

bool discardStagedSourcePackage(const fs::path& package) {
    bool reclaimed = false;
    for (const auto& staged : {package, fs::path(package.string() + ".part")}) {
        std::error_code error;
        if (fs::is_regular_file(fs::symlink_status(staged, error)) && fs::remove(staged, error)) {
            fs::remove(httpValidatorFile(staged), error);
            reclaimed = true;
        }
    }
    return reclaimed;
}

void fetchSourcePackage(const fs::path& package, const BasemapCatalogueEntry& entry, std::stop_token stop,
                        const ResourceManager* resources,
                        const BasemapSourceProgressCallback& progress) {
    const auto downloads = package.parent_path();
    fs::create_directories(downloads);
    const auto available = checkSourceDisk(downloads, 1);
    auto limit = archiveLimit;
    if (currentJobPriority() == Priority::nearbyChart && available < limit) {
        // The HTTP limit includes bytes already stored in a checkpoint.
        std::error_code error;
        const auto part = fs::file_size(package.string() + ".part", error);
        limit = std::min<std::uintmax_t>(limit, available + (error || part >= limit ? 0 : part));
    }
    const auto started = Clock::now();
    const DownloadProgress transfer = progress ? DownloadProgress([&](auto bytes, auto total) {
        progress({BasemapSourcePhase::downloading, entry.resolution, bytes, total, Clock::now() - started});
    }) : DownloadProgress{};
    // Keep the completed transfer private until the source passes validation.
    // A later invocation can extract it without requesting the body again.
    (void)downloadChartPackage(entry.url, package, limit, [](const fs::path&) {}, stop, {}, 3600, resources,
                               transfer);
}

std::pair<SourceRecord, fs::path> downloadSource(const fs::path& root, const BasemapCatalogueEntry& entry,
                                                bool offline, std::stop_token stop, const ResourceManager* resources,
                                                const BasemapSourceProgressCallback& progress, bool profile,
                                                unsigned decodeJobs) {
    const auto stage = root / "sources" / ".staging";
    SourceStage staging(stage);
    const auto package = sourcePackage(root, entry);
    std::optional<SourceRecord> record;
    bool hasArchive = fs::is_regular_file(fs::symlink_status(package));
    const auto part = fs::path(package.string() + ".part");
    const bool hasPartial = fs::is_regular_file(fs::symlink_status(part)) &&
        !readHttpValidator(httpValidatorFile(part)).empty();
    for (bool retry = hasArchive || hasPartial; ; retry = false) {
        if (!hasArchive) {
            if (offline) throw std::runtime_error("The " + std::string(basemapResolutionName(entry.resolution)) +
                                                  " basemap archive is unavailable offline");
            fetchSourcePackage(package, entry, stop, resources, progress);
        }
        try {
            record = extractArchive(package, stage, entry, stop, resources, progress, profile, decodeJobs);
            if (progress) progress({BasemapSourcePhase::validating, entry.resolution});
            validateComponents(record->files);
            validateShapefile(stage / (record->stem + ".shp"), stop, resources);
            break;
        } catch (const ResourcePressure&) {
            throw;
        } catch (const std::system_error&) {
            throw;
        } catch (const std::exception&) {
            checkStop(stop);
            discardChartDownload(package);
            if (offline || !retry) throw;
            fs::remove_all(stage);
            fs::create_directory(stage);
            hasArchive = false;
        }
    }
    if (progress) progress({BasemapSourcePhase::publishing, entry.resolution});
    publishSource(root, stage, *record, stop);
    return {std::move(*record), package};
}

std::optional<SourceRecord> copySource(const fs::path& root, const fs::path& shapefile, BasemapResolution resolution,
                                      const SourceRecord* current, std::stop_token stop,
                                      const ResourceManager* resources, bool wrapAntimeridian) {
    const auto stage = root / "sources" / ".staging";
    SourceStage staging(stage);
    const auto memory = reserve(resources, ResourceKind::preparation, 2 * bufferSize);
    SourceRecord record;
    record.source.resolution = resolution;
    record.source.wrapAntimeridian = wrapAntimeridian;
    record.stem = officialStem(resolution);
    for (const auto extension : components) {
        auto path = shapefile;
        path.replace_extension(extension);
        if (!fs::is_regular_file(fs::symlink_status(path))) {
            if (extension == ".cpg") continue;
            throw std::runtime_error("Missing basemap shapefile component " + path.string());
        }
        const auto size = fs::file_size(path);
        if (size > sourceLimit - record.source.sourceBytes) throw std::runtime_error("Basemap source exceeds its size limit");
        checkSourceDisk(stage, size);
        auto source = openCacheReadStream(path);
        record.files.push_back(writeMember(stage / (record.stem + std::string(extension)), size, stop,
            [&](char* bytes, std::size_t requested) { return std::fread(bytes, 1, requested, source.get()); }));
        if (std::fgetc(source.get()) != EOF || std::ferror(source.get())) {
            throw std::runtime_error("Basemap source changed while importing: " + path.string());
        }
        record.source.sourceBytes += size;
    }
    std::ranges::sort(record.files, {}, &FileInfo::extension);
    if (current && current->source.fingerprint == fingerprint(record.files, wrapAntimeridian)) return {};
    validateComponents(record.files);
    validateShapefile(stage / (record.stem + ".shp"), stop, resources);
    publishSource(root, stage, record, stop);
    return record;
}

std::uint64_t storageBytes(const fs::path& path) {
    std::uint64_t bytes{};
    std::error_code error;
    auto item = fs::recursive_directory_iterator(path, fs::directory_options::skip_permission_denied, error);
    for (; !error && item != fs::recursive_directory_iterator(); item.increment(error)) {
        if (!fs::is_regular_file(item->symlink_status(error)) || error) continue;
        const auto size = item->file_size(error);
        if (!error) bytes += size;
    }
    return bytes;
}

} // namespace

std::string_view basemapResolutionName(BasemapResolution resolution) {
    return levelNames.at(static_cast<std::size_t>(resolution));
}

std::optional<BasemapResolution> parseBasemapResolution(std::string_view name) {
    if (name == "all") return BasemapResolution::full;
    const auto found = std::ranges::find(levelNames, name);
    if (found == levelNames.end()) return std::nullopt;
    return static_cast<BasemapResolution>(found - levelNames.begin());
}

std::size_t largestBasemapShapefileRecord(const fs::path& shapefile, std::stop_token stop) {
    auto shx = shapefile;
    shx.replace_extension(".shx");
    auto stream = openCacheReadStream(shx);
    if (std::fseek(stream.get(), 100, SEEK_SET) != 0) throw std::runtime_error("Invalid basemap SHX index");
    std::size_t largest{};
    std::array<std::uint8_t, 8> entry;
    std::size_t entries{};
    for (std::size_t read; (read = std::fread(entry.data(), 1, entry.size(), stream.get())) != 0;) {
        if (read != entry.size()) throw std::runtime_error("Truncated basemap SHX index");
        if (++entries % 4096 == 0) checkStop(stop);
        std::size_t words{};
        for (std::size_t i = 4; i < entry.size(); ++i) words = (words << 8) | entry[i];
        if (words > maximumBasemapShapeRecordBytes / 2) {
            throw std::runtime_error("Basemap source contains an oversized polygon record");
        }
        largest = std::max(largest, words * 2);
    }
    if (std::ferror(stream.get()) != 0 || entries == 0) throw std::runtime_error("Cannot read basemap SHX index");
    return largest;
}

std::vector<BasemapCatalogueEntry> readBasemapCatalogue(const fs::path& path, std::stop_token stop) {
    std::array<std::optional<BasemapCatalogueEntry>, levelNames.size()> results;
    std::array<bool, levelNames.size()> conflicting{};
    std::string id, url, timestamp;
    bool inChart = false;
    readCatalogueXml(path, "OSM basemap catalogue", catalogueLimit, 4, stop,
        [&](xmlTextReaderPtr reader, int type, int depth) {
            const auto name = catalogueXmlString(xmlTextReaderConstLocalName(reader));
            if (depth == 0 && type == XML_READER_TYPE_ELEMENT && name != "RncProductCatalogChartCatalogs") {
                throw std::runtime_error("Unexpected basemap catalogue root");
            }
            if (depth == 1 && name == "chart") {
                if (type == XML_READER_TYPE_ELEMENT) {
                    id.clear();
                    url.clear();
                    timestamp.clear();
                    inChart = true;
                } else if (type == XML_READER_TYPE_END_ELEMENT) {
                    inChart = false;
                    const auto known = std::ranges::find(catalogueIds, id);
                    if (known == catalogueIds.end()) return;
                    const auto index = static_cast<std::size_t>(known - catalogueIds.begin());
                    const auto resolution = static_cast<BasemapResolution>(index);
                    const auto version = releaseVersion(resolution, url);
                    if (!validTimestamp(timestamp)) throw std::runtime_error("Invalid basemap catalogue timestamp");
                    auto& existing = results[index];
                    if (!existing || existing->timestamp < timestamp) {
                        existing = BasemapCatalogueEntry{resolution, url, version, timestamp};
                        conflicting[index] = false;
                    } else if (existing->timestamp == timestamp && existing->url != url) {
                        conflicting[index] = true;
                    }
                }
            }
            if (inChart && type == XML_READER_TYPE_ELEMENT && depth == 2) {
                if (name == "number") id = readXmlString(reader);
                else if (name == "zipfile_location") url = readXmlString(reader);
                else if (name == "zipfile_datetime_iso8601") timestamp = readXmlString(reader);
            }
        });
    if (std::ranges::any_of(conflicting, [](bool value) { return value; })) {
        throw std::runtime_error("Conflicting latest entries in OSM basemap catalogue");
    }
    std::vector<BasemapCatalogueEntry> entries;
    for (auto& result : results) if (result) entries.push_back(std::move(*result));
    if (entries.empty()) throw std::runtime_error("OSM basemap catalogue lists no supported resolutions");
    return entries;
}

std::vector<BasemapSource> installedBasemapSources(const fs::path& cacheDir, std::stop_token stop) {
    const auto root = cacheDir / "basemap";
    bool refreshed = false;
    bool omitted = false;
    auto records = readManifest(root, stop, &refreshed, &omitted);
    if (refreshed && !omitted) {
        // Record the times of a copied cache unless another process is busy
        // with the basemaps. The sources are verified again otherwise. Leave
        // the manifest alone while any entry is unconfirmed, such as a source
        // that cannot be read for now, so its registration is kept.
        std::unique_ptr<CacheLock> lock;
        try {
            lock = std::make_unique<CacheLock>(root / "operation.lock", std::stop_token{}, LOCK_EX | LOCK_NB);
        } catch (const std::exception&) {
        }
        if (lock) {
            records = readManifest(root, stop, &refreshed, &omitted);
            if (refreshed && !omitted) {
                try { publishManifest(root, records); } catch (const std::exception&) {}
            }
        }
    }
    return sourcesFromRecords(std::move(records));
}

BasemapSourceStorage basemapSourceStorage(const fs::path& cacheDir) {
    const auto root = cacheDir / "basemap";
    const auto staging = storageBytes(root / "sources" / ".staging");
    const auto all = storageBytes(root / "sources");
    return {all - std::min(all, staging), storageBytes(root / "downloads") + staging};
}

std::vector<BasemapSource> installBasemapSources(const fs::path& cacheDir, BasemapResolution through,
    bool offline, bool refresh, std::stop_token stop, const ResourceManager* resources,
    const BasemapSourceProgressCallback& progress, BasemapInstallOptions options) {
    HttpFetchSession connections;
    const auto root = cacheDir / "basemap";
    fs::create_directories(root);
    const CacheLock lock(root / "operation.lock", stop);
    bool refreshed = false;
    bool omitted = false;
    auto records = readManifest(root, stop, &refreshed, &omitted);
    if (refreshed && !omitted) publishManifest(root, records);
    for (const auto& record : records) reclaimSupersededSources(cacheDir, record, stop);
    const auto first = options.singleLevel ? static_cast<std::size_t>(through) : 0;
    const auto complete = [&] {
        for (std::size_t index = first; index <= static_cast<std::size_t>(through); ++index) {
            if (findLevel(records, static_cast<BasemapResolution>(index)) == records.end()) return false;
        }
        return true;
    };
    if ((offline || !refresh) && complete()) {
        return sourcesFromRecords(std::move(records));
    }
    if (progress) progress({BasemapSourcePhase::catalogue, through});
    const auto catalogue = getCatalogue(root, offline, refresh, stop);
    std::vector<const BasemapCatalogueEntry*> pending;
    for (std::size_t index = first; index <= static_cast<std::size_t>(through); ++index) {
        const auto resolution = static_cast<BasemapResolution>(index);
        const auto current = findLevel(records, resolution);
        if (current != records.end() && !refresh) continue;
        const auto entry = std::ranges::find(catalogue, resolution, &BasemapCatalogueEntry::resolution);
        if (entry == catalogue.end()) throw std::runtime_error("Catalogue has no " + std::string(basemapResolutionName(resolution)) + " basemap");
        if (current == records.end() || current->url != entry->url || current->timestamp != entry->timestamp) {
            pending.push_back(&*entry);
        }
    }

    // Start the largest archives first while installing the coarsest source
    // in the caller. Workers only write compressed archives into private
    // staging. The caller uses one extractor and publishes coarsest first.
    std::mutex progressMutex;
    const BasemapSourceProgressCallback report = progress ? BasemapSourceProgressCallback([&](const auto& update) {
        const std::lock_guard guard(progressMutex);
        progress(update);
    }) : BasemapSourceProgressCallback{};
    struct Prefetch {
        std::exception_ptr failure;
        bool retry{};
        std::jthread worker;
    };
    std::array<Prefetch, levelNames.size()> prefetches;
    const auto stopPrefetches = [&] {
        for (auto& prefetch : prefetches) prefetch.worker.request_stop();
        for (auto& prefetch : prefetches) {
            if (prefetch.worker.joinable()) prefetch.worker.join();
        }
    };
    if (!offline && options.downloadJobs > 1 && pending.size() > 1) {
        // Leave room for the foreground extraction before admitting whole
        // archives. The catalogue does not provide reliable source sizes.
        const auto available = fs::space(root).available;
        const auto transferSpace = available - std::min<std::uintmax_t>(available, sourceLimit);
        auto slots = std::min<std::uintmax_t>(options.downloadJobs, transferSpace / archiveLimit);
        if (resources) {
            const auto budget = resources->snapshot().budget;
            const auto temporary = std::min({std::uint64_t(budget.temporaryBytes), std::uint64_t(budget.cpuBytes),
                budget.sharedBytes ? std::uint64_t(budget.sharedBytes) : std::uint64_t(budget.cpuBytes)});
            slots = std::min<std::uintmax_t>(slots, (temporary - std::min(temporary, extractionMemory)) /
                chartPackageDownloadMemoryBytes);
        }
        for (auto next = pending.rbegin(); slots > 1 && *next != pending.front(); ++next) {
            const auto* entry = *next;
            const auto package = sourcePackage(root, *entry);
            if (fs::is_regular_file(fs::symlink_status(package))) continue;
            --slots;
            auto* prefetch = &prefetches[static_cast<std::size_t>(entry->resolution)];
            const auto download = [&, entry, package, prefetch](std::stop_token workerStop) {
                HttpFetchSession connections;
                try {
                    std::stop_source combined;
                    const auto cancel = [&] { combined.request_stop(); };
                    const std::stop_callback cancelOperation(stop, cancel);
                    const std::stop_callback cancelWorker(workerStop, cancel);
                    fetchSourcePackage(package, *entry, combined.get_token(), resources, report);
                } catch (const DownloadCanceled&) {
                    // The caller will reuse any checkpoint when installation continues.
                } catch (const RetryableDownloadError&) {
                    prefetch->retry = true;
                } catch (const ResourcePressure&) {
                    prefetch->retry = true;
                } catch (const std::system_error& error) {
                    if (isDiskSpaceError(error.code())) prefetch->retry = true;
                    else prefetch->failure = std::current_exception();
                } catch (...) {
                    prefetch->failure = std::current_exception();
                }
            };
            try {
                prefetch->worker = std::jthread(download);
            } catch (const std::system_error& error) {
                if (error.code() != std::errc::resource_unavailable_try_again) throw;
                stopPrefetches();
                break;
            }
        }
    }
    const auto loadSource = [&](const BasemapCatalogueEntry& entry) {
        try {
            return downloadSource(root, entry, offline, stop, resources, report, options.profile, options.decodeJobs);
        } catch (const RetryableDownloadError&) {
            // The foreground transfer can also be throttled by prefetching.
            if (!std::ranges::any_of(prefetches, [](const auto& job) { return job.worker.joinable(); })) throw;
            stopPrefetches();
            checkStop(stop);
            return downloadSource(root, entry, offline, stop, resources, report, options.profile, options.decodeJobs);
        }
    };
    const auto withDiskRecovery = [&](const BasemapCatalogueEntry& entry, auto operation) {
        try {
            return operation();
        } catch (const std::system_error& error) {
            if (offline || !isDiskSpaceError(error.code())) throw;
            stopPrefetches();
            checkStop(stop);
            // Reclaim only later downloads that can be fetched again. The
            // current checkpoint and published source generations stay intact.
            bool reclaimed = false;
            for (auto next = pending.rbegin(); next != pending.rend() && (*next)->resolution > entry.resolution;
                 ++next) {
                checkStop(stop);
                if (discardStagedSourcePackage(sourcePackage(root, **next))) reclaimed = true;
            }
            if (!reclaimed) throw;
            return operation();
        }
    };
    for (const auto* entry : pending) {
        auto& prefetch = prefetches[static_cast<std::size_t>(entry->resolution)];
        if (prefetch.worker.joinable()) prefetch.worker.join();
        checkStop(stop);
        if (prefetch.failure) std::rethrow_exception(prefetch.failure);
        if (prefetch.retry) stopPrefetches();
        const auto started = Clock::now();
        auto [record, package] = withDiskRecovery(*entry, [&] { return loadSource(*entry); });
        const auto current = findLevel(records, entry->resolution);
        auto stored = current;
        if (stored == records.end()) stored = records.insert(records.end(), std::move(record));
        else *stored = std::move(record);
        checkStop(stop);
        withDiskRecovery(*entry, [&] { publishManifest(root, records); });
        discardChartDownload(package);
        reclaimSupersededSources(cacheDir, *stored, stop);
        if (report) report({BasemapSourcePhase::installed, entry->resolution, stored->source.sourceBytes, 0,
                            Clock::now() - started});
    }
    return sourcesFromRecords(std::move(records));
}

std::vector<BasemapSource> importBasemapSources(const fs::path& cacheDir, const fs::path& directory,
    std::stop_token stop, const ResourceManager* resources, bool wrapAntimeridian) {
    if (!fs::is_directory(directory)) throw std::runtime_error("Basemap import requires a directory");
    const auto root = cacheDir / "basemap";
    fs::create_directories(root);
    const CacheLock lock(root / "operation.lock", stop);
    auto records = readManifest(root, stop);
    bool imported = false;
    for (std::size_t index = 0; index < levelNames.size(); ++index) {
        const auto resolution = static_cast<BasemapResolution>(index);
        auto path = directory / (officialStem(resolution) + ".shp");
        if (resolution == BasemapResolution::crude && !fs::exists(path)) path = directory / "basemap_crude.shp";
        if (!fs::is_regular_file(fs::symlink_status(path))) continue;
        const auto current = findLevel(records, resolution);
        auto record = copySource(root, path, resolution, current == records.end() ? nullptr : &*current,
                                 stop, resources, wrapAntimeridian);
        if (record) {
            if (current == records.end()) records.push_back(std::move(*record));
            else *current = std::move(*record);
        }
        imported = true;
    }
    if (!imported) throw std::runtime_error("No recognized OpenCPN basemap shapefiles in " + directory.string());
    checkStop(stop);
    publishManifest(root, records);
    for (const auto& record : records) reclaimSupersededSources(cacheDir, record, stop);
    return sourcesFromRecords(std::move(records));
}

} // namespace chart
