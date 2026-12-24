/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "downloader/enc_archive.hpp"
#include "enc/s101_updates.hpp"

#include <archive.h>
#include <archive_entry.h>
#ifndef _WIN32
#include <langinfo.h>
#endif
#include <locale.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t maxArchiveMetadataBytes = 16ULL << 20;
constexpr std::size_t readerBufferSize = 64 * 1024;

enum class PackageFormat { zip, rar };

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart archive operation canceled");
}

std::runtime_error archiveError(struct archive* archive, std::string message) {
    if (const char* reason = archive_error_string(archive)) {
        message.append(": ").append(reason);
    }
    return std::runtime_error(message);
}

using ArchiveReader = std::unique_ptr<struct archive, decltype(&archive_read_free)>;

std::uint64_t littleEndian(std::span<const char> bytes, std::size_t offset, std::size_t width) {
    std::uint64_t value{};
    for (std::size_t i = 0; i < width; ++i) {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + i])) << (8 * i);
    }
    return value;
}

struct ZipDirectory {
    std::uint64_t entries{};
    std::uint64_t bytes{};
    std::uint64_t offset{};
    std::uint64_t end{};
};

// The seekable libarchive reader builds an index before returning the first
// entry. Bound the directory it can allocate before opening that reader.
ZipDirectory zipDirectory(std::ifstream& input, std::uint64_t fileSize) {
    constexpr std::size_t recordSize = 22;
    constexpr std::size_t locatorSize = 20;
    constexpr std::size_t maxTrailer = 64 * 1024;
    constexpr std::size_t maxComment = 65535;
    const auto tailSize = std::min<std::uint64_t>(fileSize, recordSize + maxComment + locatorSize + maxTrailer);
    std::vector<char> tail(tailSize);
    input.seekg(static_cast<std::streamoff>(fileSize - tailSize));
    input.read(tail.data(), static_cast<std::streamsize>(tail.size()));
    if (!input || tailSize < recordSize) throw std::runtime_error("Invalid chart ZIP directory");
    for (auto i = tail.size() - recordSize + 1; i > 0;) {
        --i;
        if (littleEndian(tail, i, 4) != 0x06054b50) continue;
        const auto comment = littleEndian(tail, i + 20, 2);
        const auto afterRecord = tail.size() - i - recordSize;
        if (comment > afterRecord || afterRecord - comment > maxTrailer) continue;
        const auto zipEnd = fileSize - tailSize + i + recordSize + comment;
        if (littleEndian(tail, i + 4, 4) != 0 || littleEndian(tail, i + 8, 2) != littleEndian(tail, i + 10, 2)) {
            throw std::runtime_error("Split chart ZIP archives are unsupported");
        }
        auto entries = littleEndian(tail, i + 10, 2);
        auto bytes = littleEndian(tail, i + 12, 4);
        auto offset = littleEndian(tail, i + 16, 4);
        auto directoryEnd = fileSize - tailSize + i;
        if (i >= locatorSize && littleEndian(tail, i - locatorSize, 4) == 0x07064b50) {
            const auto locator = i - locatorSize;
            const auto zip64Offset = littleEndian(tail, locator + 8, 8);
            const auto locatorOffset = directoryEnd - locatorSize;
            if (littleEndian(tail, locator + 4, 4) != 0 || littleEndian(tail, locator + 16, 4) != 1 ||
                zip64Offset > locatorOffset || locatorOffset - zip64Offset < 56) {
                throw std::runtime_error("Invalid ZIP64 directory locator");
            }
            std::array<char, 56> zip64{};
            input.seekg(static_cast<std::streamoff>(zip64Offset));
            input.read(zip64.data(), zip64.size());
            if (!input || littleEndian(zip64, 0, 4) != 0x06064b50 ||
                littleEndian(zip64, 4, 8) != locatorOffset - zip64Offset - 12 ||
                littleEndian(zip64, 16, 8) != 0 || littleEndian(zip64, 24, 8) != littleEndian(zip64, 32, 8)) {
                throw std::runtime_error("Invalid ZIP64 directory");
            }
            entries = littleEndian(zip64, 32, 8);
            bytes = littleEndian(zip64, 40, 8);
            offset = littleEndian(zip64, 48, 8);
            directoryEnd = zip64Offset;
        }
        if (entries > maxChartArchiveEntries || bytes > maxArchiveMetadataBytes ||
            entries > bytes / 46 || offset > directoryEnd || bytes > directoryEnd - offset) {
            throw std::runtime_error("Chart ZIP directory exceeds archive limits or is invalid");
        }
        return {entries, bytes, offset, zipEnd};
    }
    throw std::runtime_error("Chart ZIP end of central directory is missing");
}

struct ArchiveReadContext {
    std::ifstream file;
    std::stop_token stop;
    std::int64_t end{};
    std::int64_t offset{};
    std::array<char, readerBufferSize> buffer;
};

la_ssize_t readBlock(archive* reader, void* opaque, const void** buffer) {
    auto& context = *static_cast<ArchiveReadContext*>(opaque);
    if (context.stop.stop_requested()) {
        archive_set_error(reader, ECANCELED, "Chart archive operation canceled");
        return -1;
    }
    const auto count = std::min<std::int64_t>(readerBufferSize, context.end - context.offset);
    if (!count) return 0;
    context.file.read(context.buffer.data(), count);
    if (!context.file) {
        archive_set_error(reader, EIO, "Cannot read chart archive bytes");
        return -1;
    }
    context.offset += count;
    *buffer = context.buffer.data();
    return count;
}

la_int64_t seekBlock(archive* reader, void* opaque, la_int64_t offset, int whence) {
    auto& context = *static_cast<ArchiveReadContext*>(opaque);
    if (context.stop.stop_requested()) {
        archive_set_error(reader, ECANCELED, "Chart archive operation canceled");
        return ARCHIVE_FATAL;
    }
    const auto base = whence == SEEK_CUR ? context.offset : whence == SEEK_END ? context.end : 0;
    if (offset < -base || offset > context.end - base) return ARCHIVE_FATAL;
    context.file.clear();
    context.file.seekg(base + offset);
    if (!context.file) {
        archive_set_error(reader, EIO, "Cannot seek chart archive");
        return ARCHIVE_FATAL;
    }
    context.offset = base + offset;
    return context.offset;
}

struct ArchiveInput {
    ResourceReservation dictionary;
    std::unique_ptr<ArchiveReadContext> context;
    ArchiveReader reader;
    PackageFormat format;
    ZipDirectory zip;
};

ArchiveInput openArchive(const fs::path& path, std::stop_token stop, ResourceReservation& reservation,
                         const ResourceManager* resources) {
    checkStop(stop);
    if (!fs::is_regular_file(fs::symlink_status(path)) || fs::file_size(path) > maxEncArchiveBytes) {
        throw std::runtime_error("Chart exchange set must be a regular archive no larger than 1 GiB: " + path.string());
    }
    const auto fileSize = fs::file_size(path);
    std::ifstream input(path, std::ios::binary);
    std::array<char, 4> prefix{};
    input.read(prefix.data(), prefix.size());
    if (!input) throw std::runtime_error("Cannot read chart archive " + path.string());
    const auto format = std::string_view(prefix.data(), prefix.size()).starts_with("PK") ? PackageFormat::zip :
                        PackageFormat::rar;
    ZipDirectory zip;
    if (format == PackageFormat::zip) zip = zipDirectory(input, fileSize);
    else if (std::string_view(prefix.data(), prefix.size()) != "Rar!") {
        throw std::runtime_error("Unsupported chart archive format: " + path.string());
    }
    // Libarchive owns its index and names in addition to our validated manifest.
    // Estimate independent reader allocations from the checked directory size.
    // The packaged RAR decoder's dictionary can reach 64 MiB, with a second
    // buffer for filter output. Include both while either inspecting a solid
    // archive or reading its contents.
    ResourceReservation dictionary;
    if (format == PackageFormat::zip) {
        if (!reservation.tryGrow(zip.bytes + zip.bytes / 46 * 256)) {
            throw ResourcePressure("Chart archive directory exceeds the preparation memory budget");
        }
    } else if (resources) {
        // Multiple Peruvian downloads can finish together. Only one RAR
        // dictionary fits a typical viewer budget. Let the current reader
        // drain before admitting the next, without relaxing the memory cap.
        const auto priority = std::max(currentJobPriority(), Priority::visibleChart);
        auto charge = resources->reserve(ResourceKind::decompression, 128ULL << 20, stop, priority,
                                         std::chrono::seconds(2));
        checkStop(stop);
        if (!charge) throw ResourcePressure("RAR decoder exceeds the preparation memory budget");
        dictionary = std::move(*charge);
    }
    // ELWIS appends a server footer after a complete ZIP. Limit the
    // seekable view to the validated ZIP while leaving the artifact intact.
    input.clear();
    input.seekg(0);
    auto context = std::make_unique<ArchiveReadContext>();
    context->file = std::move(input);
    context->stop = stop;
    context->end = static_cast<std::int64_t>(format == PackageFormat::zip ? zip.end : fileSize);
    ArchiveReader reader(archive_read_new(), archive_read_free);
    if (!reader) throw std::runtime_error("Cannot allocate chart archive reader");
    const auto setup = format == PackageFormat::zip
        ? archive_read_support_format_zip_seekable(reader.get())
        : std::min(archive_read_support_format_rar(reader.get()), archive_read_support_format_rar5(reader.get()));
    if (setup != ARCHIVE_OK || archive_read_set_seek_callback(reader.get(), seekBlock) != ARCHIVE_OK ||
        archive_read_open(reader.get(), context.get(), nullptr, readBlock, nullptr) != ARCHIVE_OK) {
        throw archiveError(reader.get(), "Cannot open chart archive " + path.string());
    }
    return {std::move(dictionary), std::move(context), std::move(reader), format, zip};
}

struct Entry {
    fs::path path;
    std::uint64_t size{};
    bool directory{};
};

Entry safeEntry(struct archive_entry* entry) {
    const char* name = archive_entry_pathname_utf8(entry);
    if (!name) name = archive_entry_pathname(entry);
    const auto type = archive_entry_filetype(entry);
    const std::string_view raw = name ? name : "";
    const auto path = chartArchiveMemberPath(raw);
    const bool rootDirectory = type == AE_IFDIR && (raw == "." || raw == "./");
    if ((!path && !rootDirectory) || archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
        archive_entry_is_encrypted(entry) > 0 || (type != AE_IFREG && type != AE_IFDIR)) {
        throw std::runtime_error("Unsafe, encrypted or invalid chart archive entry");
    }
    if (type == AE_IFDIR) return {path.value_or(fs::path{}), 0, true};
    const auto size = archive_entry_size(entry);
    if (!archive_entry_size_is_set(entry) || size < 0) throw std::runtime_error("Invalid chart archive entry size");
    return {*path, static_cast<std::uint64_t>(size), false};
}

#ifdef _WIN32
class ArchiveFilenameLocale {
public:
    ArchiveFilenameLocale() : previousMode_(_configthreadlocale(_ENABLE_PER_THREAD_LOCALE)) {
        if (const char* name = std::setlocale(LC_CTYPE, nullptr)) previous_ = name;
        std::setlocale(LC_CTYPE, ".UTF-8");
    }
    ~ArchiveFilenameLocale() {
        if (!previous_.empty()) std::setlocale(LC_CTYPE, previous_.c_str());
        _configthreadlocale(previousMode_);
    }
    ArchiveFilenameLocale(const ArchiveFilenameLocale&) = delete;
    ArchiveFilenameLocale& operator=(const ArchiveFilenameLocale&) = delete;
private:
    int previousMode_;
    std::string previous_;
};
#else
locale_t openUtf8Locale() {
    for (const char* name : {"C.UTF-8", "C.utf8", "", "en_US.UTF-8"}) {
        const auto candidate = newlocale(LC_CTYPE_MASK, name, nullptr);
        if (!candidate) continue;
        if (std::string_view(nl_langinfo_l(CODESET, candidate)) == "UTF-8") return candidate;
        freelocale(candidate);
    }
    return {};
}

class ArchiveFilenameLocale {
public:
    ArchiveFilenameLocale() {
        if (std::string_view(nl_langinfo(CODESET)) == "UTF-8") return;
        // Threads share one locale for the life of the process. Opening it for
        // each archive makes glibc load and unload its tables every time.
        static const locale_t utf8 = openUtf8Locale();
        if (utf8) previous_ = uselocale(utf8);
    }
    ~ArchiveFilenameLocale() {
        if (previous_) uselocale(previous_);
    }
    ArchiveFilenameLocale(const ArchiveFilenameLocale&) = delete;
    ArchiveFilenameLocale& operator=(const ArchiveFilenameLocale&) = delete;

private:
    locale_t previous_{};
};
#endif

template<class Visit>
void visitEntries(const fs::path& package, std::stop_token stop, ResourceReservation& reservation,
                  const ResourceManager* resources, const Visit& visit, bool zipOnly = false) {
    // ZIP Unicode path metadata is converted to the current thread locale
    // by libarchive, even when the caller requests the UTF-8 pathname.
    const ArchiveFilenameLocale utf8FilenameLocale;
    const auto input = openArchive(package, stop, reservation, resources);
    if (zipOnly && input.format != PackageFormat::zip) throw std::runtime_error("ENC cell virtualization requires ZIP");
    archive_entry* entry{};
    std::size_t count{};
    for (;;) {
        checkStop(stop);
        const auto status = archive_read_next_header(input.reader.get(), &entry);
        if (status == ARCHIVE_EOF) break;
        if (status != ARCHIVE_OK) {
#ifndef _WIN32
            const auto* reason = archive_error_string(input.reader.get());
            if (reason && std::string_view(reason).starts_with("Pathname cannot be converted") &&
                std::string_view(nl_langinfo(CODESET)) != "UTF-8") {
                throw std::runtime_error(std::string(reason) +
                    " Restore the C.UTF-8 locale from Debian's libc-bin package to read chart archive filenames.");
            }
#endif
            throw archiveError(input.reader.get(), "Cannot read chart archive entries");
        }
        if (++count > maxChartArchiveEntries) throw std::runtime_error("Chart archive contains too many entries");
        visit(safeEntry(entry), input.reader.get());
    }
    if (input.format == PackageFormat::zip && count != input.zip.entries) {
        throw std::runtime_error("Chart ZIP directory entry count does not match its headers");
    }
}

ResourceReservation reserveScan(const ResourceManager* resources) {
    if (!resources) return {};
    auto reservation = resources->tryReserve(ResourceKind::decompression, 4 * readerBufferSize);
    if (!reservation) throw ResourcePressure("Chart archive scan exceeds the preparation memory budget");
    return std::move(*reservation);
}

ChartArchiveManifest readManifest(const fs::path& package, std::stop_token stop, std::uint64_t expandedLimit,
                                  const ResourceManager* resources, bool zipOnly,
                                  std::size_t metadataLimit = maxArchiveMetadataBytes) {
    const auto limit = std::min(expandedLimit, maxChartArchiveExpandedBytes);
    auto working = reserveScan(resources);
    ChartArchiveManifest result;
    std::vector<Entry> entries;
    std::size_t manifestBytes{};
    visitEntries(package, stop, working, resources, [&](Entry entry, archive*) {
        if (entry.path.empty()) return;
        if (entry.size > limit - result.expandedBytes) {
            throw std::runtime_error("Chart archive exceeds the expanded limit of " + std::to_string(limit) + " bytes");
        }
        result.expandedBytes += entry.size;
        const auto& path = entry.path.generic_string();
        const auto bytes = 2 * (sizeof(Entry) + sizeof(ChartArchiveFile)) +
                           2 * path.size() + 128 * (1 + std::ranges::count(path, '/'));
        if (bytes > metadataLimit - manifestBytes) {
            throw std::runtime_error("Chart archive contains too much member metadata");
        }
        if (!working.tryGrow(bytes)) {
            throw ResourcePressure("Chart archive manifest exceeds the preparation memory budget");
        }
        manifestBytes += bytes;
        entries.push_back(std::move(entry));
    }, zipOnly);
    std::ranges::sort(entries, {}, &Entry::path);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        if (i && entry.path == entries[i - 1].path) {
            throw std::runtime_error("Duplicate chart archive entry: " + entry.path.string());
        }
        if (!entry.directory && i + 1 < entries.size()) {
            const auto& next = entries[i + 1].path;
            if (std::ranges::mismatch(entry.path, next).in1 == entry.path.end()) {
                throw std::runtime_error("Chart archive uses a regular file as a directory: " + entry.path.string());
            }
        }
    }
    for (auto& entry : entries) {
        if (!entry.directory) result.files.push_back({std::move(entry.path), entry.size});
    }
    working.shrink(manifestBytes);
    result.reservation = std::move(working);
    return result;
}

std::vector<fs::path> baseMembers(const ChartArchiveManifest& manifest) {
    std::vector<fs::path> result;
    for (const auto& file : manifest.files) {
        // S-101 charts leave their archive to join updates from other sets.
        if (file.path.extension() == ".000" && !isS101FileName(file.path.stem().string())) result.push_back(file.path);
    }
    if (result.empty()) throw std::runtime_error("Chart archive contains no .000 base cells");
    return result;
}


} // namespace

std::optional<fs::path> chartArchiveMemberPath(std::string_view name) {
    if (name.empty() || name.size() > 1024 || name.front() == '/' ||
        std::ranges::any_of(name, [](unsigned char c) {
            return c < 0x20 || c == 0x7f || c == '\\' || c == ':' || c == '{' || c == '}';
        })) return {};
    fs::path result;
    std::size_t depth{};
    for (const auto& component : fs::path(name)) {
        if (component == ".." || ++depth > 32) return {};
        if (component != "." && !component.empty()) result /= component;
    }
    if (result.empty()) return {};
    return result;
}

ChartArchiveManifest readChartArchiveManifest(const fs::path& package, std::stop_token stop, std::uint64_t expandedLimit,
                                              const ResourceManager* resources) {
    return readManifest(package, stop, expandedLimit, resources, false);
}

void visitChartArchiveFiles(const fs::path& package, const ChartArchiveManifest& manifest,
                            const std::vector<fs::path>& members, const ChartArchiveVisit& visit,
                            std::stop_token stop, const ResourceManager* resources) {
    checkStop(stop);
    const std::set<fs::path> requested(members.begin(), members.end());
    for (const auto& member : requested) {
        if (!std::ranges::binary_search(manifest.files, member, {}, &ChartArchiveFile::path)) {
            throw std::runtime_error("Chart archive has no requested member: " + member.string());
        }
    }
    const auto total = members.empty() ? manifest.files.size() : requested.size();
    std::size_t visitedCount{};
    auto working = reserveScan(resources);
    if (!working.tryGrow((manifest.files.size() + 7) / 8 + members.size() * 1024)) {
        throw ResourcePressure("Chart archive selection exceeds the preparation memory budget");
    }
    std::vector<bool> visited(manifest.files.size());
    visitEntries(package, stop, working, resources, [&](const Entry& entry, archive* reader) {
        if (entry.directory || (!members.empty() && !requested.contains(entry.path))) return;
        const auto file = std::ranges::lower_bound(manifest.files, entry.path, {}, &ChartArchiveFile::path);
        if (file == manifest.files.end() || file->path != entry.path || file->size != entry.size) {
            throw std::runtime_error("Chart archive changed during extraction");
        }
        const auto index = static_cast<std::size_t>(file - manifest.files.begin());
        if (visited[index]) throw std::runtime_error("Chart archive repeated a member");
        visited[index] = true;
        ++visitedCount;
        std::uint64_t bytes{};
        visit(*file, [&](char* data, std::size_t size) {
            checkStop(stop);
            const auto count = archive_read_data(reader, data, size);
            if (count < 0) throw archiveError(reader, "Cannot read chart archive entry");
            if (static_cast<std::uint64_t>(count) > file->size - bytes) {
                throw std::runtime_error("Chart archive entry exceeds its validated size");
            }
            bytes += static_cast<std::uint64_t>(count);
            return static_cast<std::size_t>(count);
        });
    });
    if (visitedCount != total) throw std::runtime_error("Chart archive lost members");
}

void extractChartArchiveFiles(const fs::path& package, const ChartArchiveManifest& manifest, const fs::path& staging,
                              const std::vector<fs::path>& members, std::stop_token stop,
                              const ResourceManager* resources) {
    checkStop(stop);
    ResourceReservation disk;
    if (resources) {
        auto bytes = manifest.expandedBytes;
        if (!members.empty()) {
            bytes = 0;
            const std::set<fs::path> requested(members.begin(), members.end());
            for (const auto& path : requested) {
                const auto file = std::ranges::lower_bound(manifest.files, path, {}, &ChartArchiveFile::path);
                if (file == manifest.files.end() || file->path != path) {
                    throw std::runtime_error("Chart archive has no requested member: " + path.string());
                }
                bytes += file->size;
            }
        }
        auto reservation = resources->tryReserve(ResourceKind::disk, bytes);
        if (!reservation) throw ResourcePressure("Chart archive extraction exceeds the disk budget");
        disk = std::move(*reservation);
    }
    if (!fs::create_directory(staging)) throw std::runtime_error("Chart archive staging directory already exists");
    visitChartArchiveFiles(package, manifest, members, [&](const ChartArchiveFile& file, const ChartArchiveRead& read) {
        const auto target = staging / file.path;
        fs::create_directories(target.parent_path());
        std::ofstream output(target, std::ios::binary);
        output.exceptions(std::ios::failbit | std::ios::badbit);
        std::array<char, readerBufferSize> buffer{};
        std::uint64_t written{};
        for (auto count = read(buffer.data(), buffer.size()); count; count = read(buffer.data(), buffer.size())) {
            output.write(buffer.data(), static_cast<std::streamsize>(count));
            written += count;
        }
        if (written != file.size) throw std::runtime_error("Chart archive entry is truncated");
        output.close();
    }, stop, resources);
}

namespace {

constexpr std::uint32_t zipLocalSignature = 0x04034b50;
constexpr std::uint32_t zipCentralSignature = 0x02014b50;
constexpr std::uint32_t zipEndSignature = 0x06054b50;
constexpr std::uint64_t zip32Limit = 0xffffffff;

void putLittleEndian(std::string& out, std::uint64_t value, std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
}

} // namespace

struct ChartZipCopier::State {
    struct Member {
        std::uint64_t header{};
        std::uint64_t compressed{};
        std::uint32_t crc{};
        std::uint16_t flags{}, method{}, time{}, date{};
        bool listed{};
    };

    State(const ChartArchiveManifest& files, std::stop_token token, ResourceReservation reservation)
        : manifest(files), stop(std::move(token)), working(std::move(reservation)) {}

    const ChartArchiveManifest& manifest;
    std::stop_token stop;
    ResourceReservation working;
    std::ifstream input;
    // Member data precedes the central directory.
    std::uint64_t dataEnd{};
    std::vector<Member> members;
    std::vector<char> buffer = std::vector<char>(readerBufferSize);
};

ChartZipCopier::ChartZipCopier(const fs::path& zip, const ChartArchiveManifest& manifest, std::stop_token stop,
                               const ResourceManager* resources)
    : state_(std::make_unique<State>(manifest, stop, reserveScan(resources))) {
    auto& state = *state_;
    checkStop(stop);
    if (!fs::is_regular_file(fs::symlink_status(zip)) || fs::file_size(zip) > maxEncArchiveBytes) {
        throw std::runtime_error("Chart exchange set must be a regular archive no larger than 1 GiB: " + zip.string());
    }
    state.input.open(zip, std::ios::binary);
    std::array<char, 2> prefix{};
    state.input.read(prefix.data(), prefix.size());
    if (!state.input || std::string_view(prefix.data(), prefix.size()) != "PK") {
        throw std::runtime_error("Copying chart archive members requires a ZIP: " + zip.string());
    }
    const auto directory = zipDirectory(state.input, fs::file_size(zip));
    if (!state.working.tryGrow(directory.bytes + manifest.files.size() * sizeof(State::Member))) {
        throw ResourcePressure("Chart ZIP directory exceeds the preparation memory budget");
    }
    state.dataEnd = directory.offset;
    state.members.resize(manifest.files.size());
    {
        std::vector<char> records(directory.bytes);
        state.input.clear();
        state.input.seekg(static_cast<std::streamoff>(directory.offset));
        state.input.read(records.data(), static_cast<std::streamsize>(records.size()));
        if (!state.input) throw std::runtime_error("Cannot read chart ZIP directory: " + zip.string());
        std::uint64_t copied{};
        std::size_t at{};
        for (std::uint64_t entry = 0; entry < directory.entries; ++entry) {
            checkStop(stop);
            if (records.size() - at < 46 || littleEndian(records, at, 4) != zipCentralSignature) {
                throw std::runtime_error("Invalid chart ZIP directory entry");
            }
            const auto nameLength = littleEndian(records, at + 28, 2);
            const auto extraLength = littleEndian(records, at + 30, 2);
            const auto record = 46 + nameLength + extraLength + littleEndian(records, at + 32, 2);
            if (records.size() - at < record) throw std::runtime_error("Truncated chart ZIP directory entry");
            State::Member member{
                littleEndian(records, at + 42, 4), littleEndian(records, at + 20, 4),
                static_cast<std::uint32_t>(littleEndian(records, at + 16, 4)),
                static_cast<std::uint16_t>(littleEndian(records, at + 8, 2)),
                static_cast<std::uint16_t>(littleEndian(records, at + 10, 2)),
                static_cast<std::uint16_t>(littleEndian(records, at + 12, 2)),
                static_cast<std::uint16_t>(littleEndian(records, at + 14, 2)), true};
            auto size = littleEndian(records, at + 24, 4);
            // A ZIP64 field holds, in order, each value saturated in the fixed record.
            for (auto extra = at + 46 + nameLength, end = extra + extraLength; end - extra >= 4;) {
                const auto id = littleEndian(records, extra, 2);
                const auto length = littleEndian(records, extra + 2, 2);
                extra += 4;
                if (length > end - extra) throw std::runtime_error("Invalid chart ZIP extra field");
                if (id == 1) {
                    auto field = extra;
                    for (auto* value : {&size, &member.compressed, &member.header}) {
                        if (*value != zip32Limit) continue;
                        if (extra + length - field < 8) throw std::runtime_error("Invalid ZIP64 member field");
                        *value = littleEndian(records, field, 8);
                        field += 8;
                    }
                }
                extra += length;
            }
            const std::string_view name(records.data() + at + 46, nameLength);
            at += record;
            const auto path = chartArchiveMemberPath(name);
            const auto file = path ? std::ranges::lower_bound(manifest.files, *path, {}, &ChartArchiveFile::path)
                                   : manifest.files.end();
            if (file == manifest.files.end() || file->path != *path) {
                // The manifest omits directories.
                if (size == 0) continue;
                throw std::runtime_error("Chart ZIP directory does not match its entries");
            }
            auto& slot = state.members[static_cast<std::size_t>(file - manifest.files.begin())];
            if (slot.listed || size != file->size) {
                throw std::runtime_error("Chart ZIP directory does not match its entries: " + file->path.string());
            }
            if (member.flags & 0x2041) throw std::runtime_error("Encrypted chart ZIP member: " + file->path.string());
            if (member.method != 0 && member.method != 8) {
                throw std::runtime_error("Unsupported compression in chart ZIP member: " + file->path.string());
            }
            // Members cannot overlap, so together they fit before the directory.
            copied += member.compressed;
            if ((member.method == 0 && member.compressed != size) || member.header >= state.dataEnd ||
                member.compressed > state.dataEnd - member.header || copied > state.dataEnd) {
                throw std::runtime_error("Invalid chart ZIP member bounds: " + file->path.string());
            }
            slot = member;
        }
        if (std::ranges::any_of(state.members, [](const State::Member& member) { return !member.listed; })) {
            throw std::runtime_error("Chart ZIP directory does not match its entries");
        }
    }
    if (state.working.bytes() > directory.bytes) state.working.shrink(state.working.bytes() - directory.bytes);
}

ChartZipCopier::~ChartZipCopier() = default;

void ChartZipCopier::copy(const std::vector<std::size_t>& files, const fs::path& output) {
    auto& state = *state_;
    checkStop(state.stop);
    if (files.size() >= 0xffff) throw std::runtime_error("Too many members for one chart ZIP");
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    std::string header;
    std::string central;
    std::uint64_t offset{};
    for (const auto index : files) {
        checkStop(state.stop);
        const auto& member = state.members.at(index);
        const auto& file = state.manifest.files[index];
        // Local headers may add their own extra fields and defer sizes to a data descriptor.
        std::array<char, 30> local{};
        state.input.clear();
        state.input.seekg(static_cast<std::streamoff>(member.header));
        state.input.read(local.data(), local.size());
        if (!state.input || littleEndian(local, 0, 4) != zipLocalSignature || littleEndian(local, 8, 2) != member.method) {
            throw std::runtime_error("Invalid chart ZIP local header: " + file.path.string());
        }
        std::string localName(littleEndian(local, 26, 2), '\0');
        state.input.read(localName.data(), static_cast<std::streamsize>(localName.size()));
        const auto data = member.header + local.size() + localName.size() + littleEndian(local, 28, 2);
        if (!state.input || chartArchiveMemberPath(localName) != file.path || data > state.dataEnd ||
            member.compressed > state.dataEnd - data) {
            throw std::runtime_error("Invalid chart ZIP local header: " + file.path.string());
        }
        if (offset >= zip32Limit) throw std::runtime_error("Chart ZIP copy exceeds 4 GiB");
        const auto name = file.path.generic_u8string();
        const bool utf8 = std::ranges::any_of(name, [](char8_t c) { return c >= 0x80; });
        const auto flags = static_cast<std::uint16_t>((member.flags & 0x0006) | (utf8 ? 0x0800 : 0));
        const auto version = member.method == 8 ? 20 : 10;
        // Sizes and CRC come from the directory, so the copy needs no data descriptor.
        const auto describe = [&](std::string& record) {
            putLittleEndian(record, version, 2);
            putLittleEndian(record, flags, 2);
            putLittleEndian(record, member.method, 2);
            putLittleEndian(record, member.time, 2);
            putLittleEndian(record, member.date, 2);
            putLittleEndian(record, member.crc, 4);
            putLittleEndian(record, member.compressed, 4);
            putLittleEndian(record, file.size, 4);
            putLittleEndian(record, name.size(), 2);
            putLittleEndian(record, 0, 2);
        };
        header.clear();
        putLittleEndian(header, zipLocalSignature, 4);
        describe(header);
        header.append(reinterpret_cast<const char*>(name.data()), name.size());
        out.write(header.data(), static_cast<std::streamsize>(header.size()));
        state.input.seekg(static_cast<std::streamoff>(data));
        for (auto remaining = member.compressed; remaining;) {
            checkStop(state.stop);
            const auto count = static_cast<std::streamsize>(std::min<std::uint64_t>(remaining, state.buffer.size()));
            state.input.read(state.buffer.data(), count);
            if (!state.input) throw std::runtime_error("Cannot read chart ZIP member: " + file.path.string());
            out.write(state.buffer.data(), count);
            remaining -= static_cast<std::uint64_t>(count);
        }
        putLittleEndian(central, zipCentralSignature, 4);
        putLittleEndian(central, 0x031e, 2); // Unix, ZIP 3.0
        describe(central);
        putLittleEndian(central, 0, 2 + 2 + 2);
        putLittleEndian(central, 0100644u << 16, 4);
        putLittleEndian(central, offset, 4);
        central.append(reinterpret_cast<const char*>(name.data()), name.size());
        offset += header.size() + member.compressed;
    }
    if (offset + central.size() > zip32Limit) throw std::runtime_error("Chart ZIP copy exceeds 4 GiB");
    header.clear();
    putLittleEndian(header, zipEndSignature, 4);
    putLittleEndian(header, 0, 4);
    putLittleEndian(header, files.size(), 2);
    putLittleEndian(header, files.size(), 2);
    putLittleEndian(header, central.size(), 4);
    putLittleEndian(header, offset, 4);
    putLittleEndian(header, 0, 2);
    out.write(central.data(), static_cast<std::streamsize>(central.size()));
    out.write(header.data(), static_cast<std::streamsize>(header.size()));
    out.close();
}

ChartArchiveManifest readNoaaNationalManifest(const fs::path& zip, std::stop_token stop, const ResourceManager* resources) {
    // NOAA bundles over 27,000 members. Keep the smaller limit for individual packages.
    return readManifest(zip, stop, maxChartArchiveExpandedBytes, resources, true, 32ULL << 20);
}

void validateNoaaCellArchive(const fs::path& zip, const std::string& id, std::stop_token stop) {
    const auto manifest = readManifest(zip, stop, maxChartArchiveExpandedBytes, nullptr, true);
    const auto expected = id + ".000";
    const auto matched = std::ranges::count_if(manifest.files, [&](const ChartArchiveFile& file) {
        return file.path.filename() == expected;
    });
    if (matched != 1) {
        throw std::runtime_error(matched ? "NOAA ZIP contains duplicate base cells for " + id :
                                           "NOAA ZIP has no base cell for " + id);
    }
}

std::vector<fs::path> listEncArchiveCells(const fs::path& zip, std::stop_token stop, std::uint64_t expandedLimit,
                                         const ResourceManager* resources) {
    auto manifest = readManifest(zip, stop, expandedLimit, resources, true);
    auto members = baseMembers(manifest);
    const auto archive = "/vsizip/{" + fs::absolute(zip).lexically_normal().string() + "}";
    for (auto& member : members) member = fs::path(archive) / member;
    return members;
}

} // namespace chart
