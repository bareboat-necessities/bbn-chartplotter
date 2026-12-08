#include "downloader/enc_archive.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t maxExpandedBytes = 3 * maxEncArchiveBytes;
constexpr std::size_t maxArchiveEntries = 100'000;

std::runtime_error archiveError(struct archive* archive, std::string message) {
    if (const char* reason = archive_error_string(archive)) {
        message.append(": ").append(reason);
    }
    return std::runtime_error(message);
}

using ZipReader = std::unique_ptr<struct archive, decltype(&archive_read_free)>;

ZipReader openZip(const fs::path& zip) {
    if (!fs::is_regular_file(zip) || fs::file_size(zip) > maxEncArchiveBytes) {
        throw std::runtime_error("ENC exchange set must be a regular ZIP file no larger than 1 GiB: " + zip.string());
    }
    ZipReader reader(archive_read_new(), archive_read_free);
    if (!reader || archive_read_support_format_zip(reader.get()) != ARCHIVE_OK) {
        throw std::runtime_error("Cannot initialize ENC ZIP reader");
    }
    if (archive_read_open_filename(reader.get(), zip.c_str(), 64 * 1024) != ARCHIVE_OK) {
        throw archiveError(reader.get(), "Cannot open ENC ZIP " + zip.string());
    }
    return reader;
}

fs::path memberPath(archive_entry* entry) {
    const char* raw = archive_entry_pathname(entry);
    const std::string_view name = raw ? raw : "";
    if (name.empty() || name.size() > 1024 || name.front() == '/' ||
        name.find_first_of("\\:\r\n") != std::string_view::npos) {
        throw std::runtime_error("Invalid ENC ZIP entry path");
    }
    fs::path result;
    for (const auto& component : fs::path(name)) {
        if (component == "..") {
            throw std::runtime_error("Parent paths are invalid in ENC ZIP entries");
        }
        if (component != "." && !component.empty()) {
            result /= component;
        }
    }
    return result;
}

} // namespace

void validateNoaaCellArchive(const fs::path& zip, const std::string& id, std::stop_token stop) {
    const auto reader = openZip(zip);
    const auto expectedFile = id + ".000";
    bool matched = false;
    std::size_t entryCount = 0;
    archive_entry* entry = nullptr;
    int status{};
    while ((status = archive_read_next_header(reader.get(), &entry)) == ARCHIVE_OK) {
        if (stop.stop_requested()) throw std::runtime_error("NOAA download canceled");
        if (++entryCount > maxArchiveEntries) {
            throw std::runtime_error("ENC ZIP contains too many entries");
        }
        const auto relative = memberPath(entry);
        if (relative.filename() == expectedFile && archive_entry_filetype(entry) == AE_IFREG) {
            if (matched) {
                throw std::runtime_error("NOAA ZIP contains duplicate base cells for " + id);
            }
            matched = true;
        }
    }
    if (status != ARCHIVE_EOF) {
        throw archiveError(reader.get(), "Cannot read NOAA ENC ZIP entries for " + id);
    }
    if (!matched) {
        throw std::runtime_error("NOAA ZIP has no base cell for " + id);
    }
}

std::vector<fs::path> extractEncArchive(const fs::path& zip, const fs::path& dir, std::stop_token stop,
                                       std::uint64_t expandedLimit) {
    const auto reader = openZip(zip);
    const auto limit = std::min(expandedLimit, maxExpandedBytes);
    fs::create_directories(dir);
    if (!fs::is_directory(fs::symlink_status(dir)) || !fs::is_empty(dir)) {
        throw std::runtime_error("ENC ZIP extraction directory must be a private empty directory");
    }
    std::vector<fs::path> cells;
    std::uint64_t expandedBytes = 0;
    std::size_t entryCount = 0;
    std::array<char, 64 * 1024> buffer{};
    archive_entry* entry = nullptr;
    int status{};
    while ((status = archive_read_next_header(reader.get(), &entry)) == ARCHIVE_OK) {
        if (stop.stop_requested()) {
            throw std::runtime_error("ENC ZIP extraction canceled");
        }
        if (++entryCount > maxArchiveEntries) {
            throw std::runtime_error("ENC ZIP contains too many entries");
        }
        const auto relative = memberPath(entry);
        const auto target = dir / relative;
        const auto type = archive_entry_filetype(entry);
        if (archive_entry_hardlink(entry) || archive_entry_symlink(entry)) {
            throw std::runtime_error("Links are invalid in ENC ZIP entries");
        }
        if (type == AE_IFDIR) {
            fs::create_directories(target);
            continue;
        }
        if (relative.empty() || type != AE_IFREG || fs::exists(target)) {
            throw std::runtime_error("Invalid or duplicate ENC ZIP entry: " + relative.string());
        }
        const auto declaredSize = archive_entry_size(entry);
        if (declaredSize < 0 || static_cast<std::uint64_t>(declaredSize) > limit - expandedBytes) {
            throw std::runtime_error("ENC ZIP exceeds the extraction limit of " + std::to_string(limit) + " bytes");
        }
        fs::create_directories(target.parent_path());
        std::ofstream output(target, std::ios::binary);
        output.exceptions(std::ios::badbit | std::ios::failbit);
        for (;;) {
            if (stop.stop_requested()) {
                throw std::runtime_error("ENC ZIP extraction canceled");
            }
            const auto bytes = archive_read_data(reader.get(), buffer.data(), buffer.size());
            if (bytes < 0) {
                throw archiveError(reader.get(), "Cannot extract ENC ZIP entry " + relative.string());
            }
            if (bytes == 0) {
                break;
            }
            if (static_cast<std::uint64_t>(bytes) > limit - expandedBytes) {
                throw std::runtime_error("ENC ZIP exceeds the extraction limit of " + std::to_string(limit) + " bytes");
            }
            expandedBytes += static_cast<std::uint64_t>(bytes);
            output.write(buffer.data(), bytes);
        }
        output.close();
        if (relative.extension() == ".000") {
            cells.push_back(target);
        }
    }
    if (status != ARCHIVE_EOF) {
        throw archiveError(reader.get(), "Cannot read ENC ZIP entries");
    }
    if (cells.empty()) {
        throw std::runtime_error("ENC ZIP contains no .000 base cells");
    }
    std::ranges::sort(cells);
    return cells;
}

} // namespace chart
