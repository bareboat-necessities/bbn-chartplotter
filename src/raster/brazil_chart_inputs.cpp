/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/brazil_chart_inputs.hpp"

#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "util/cache_file.hpp"
#include "util/cache_lock.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t snapshotBytes = 247'737'112;
constexpr std::uint64_t maxSnapshotBytes = 256ULL << 20;
constexpr std::uint64_t maxExpandedSnapshotBytes = 1ULL << 30;
constexpr std::size_t maxHeaderBytes = 256 * 1024;
constexpr std::string_view snapshotDigest = "ca6b4a3dd49e8885cf8b600fdadd95127dfca2f04a51843e68e9460d08e0744e";

using ArchiveReader = std::unique_ptr<archive, decltype(&archive_read_free)>;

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

bool matchesSnapshot(const fs::path& path, std::stop_token stop) {
    if (!fs::is_regular_file(fs::symlink_status(path)) || fs::file_size(path) != snapshotBytes) return false;
    using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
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
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned length{};
    if (EVP_DigestFinal_ex(digest.get(), bytes.data(), &length) != 1 || length * 2 != snapshotDigest.size()) {
        throw std::runtime_error("Cannot finish the Brazil raster archive digest");
    }
    constexpr std::string_view hex = "0123456789abcdef";
    for (unsigned i = 0; i < length; ++i) {
        if (hex[bytes[i] >> 4] != snapshotDigest[2 * i] || hex[bytes[i] & 15] != snapshotDigest[2 * i + 1]) {
            return false;
        }
    }
    return true;
}

void readArchiveMember(archive* reader, std::uint64_t expectedBytes, const fs::path& destination,
                       std::stop_token stop) {
    std::ofstream output;
    if (!destination.empty()) {
        fs::create_directories(destination.parent_path());
        output.open(destination, std::ios::binary);
        if (!output) throw std::runtime_error("Cannot stage " + destination.string());
    }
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
        if (output.is_open() && !output.write(buffer.data(), size)) {
            throw std::runtime_error("Cannot write " + destination.string());
        }
    }
    if (expectedBytes != 0) throw std::runtime_error("Truncated Brazil raster archive member");
    if (output.is_open()) {
        output.close();
        if (!output) throw std::runtime_error("Cannot finish " + destination.string());
    }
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

fs::path downloadBrazilRasterSnapshot(const fs::path& cacheDirectory, std::stop_token stop) {
    const auto cache = cacheDirectory / "providers" / "brasil" / "snapshots";
    fs::create_directories(cache);
    const auto destination = cache / "br_rnc-20251113.tar.xz";
    const CacheLock lock(destination.string() + ".lock", stop);
    if (matchesSnapshot(destination, stop)) {
        markCacheEntryUsed(destination);
        return destination;
    }
    return downloadChartPackage(brazilRasterSnapshotUrl, destination, maxSnapshotBytes, [&](const fs::path& path) {
        if (!matchesSnapshot(path, stop)) throw std::runtime_error("Brazil raster archive does not match the pinned SHA-256");
    }, stop);
}

void extractBrazilRasterSnapshot(const fs::path& package, const fs::path& staging, std::stop_token stop) {
    checkStop(stop);
    if (!fs::is_regular_file(fs::symlink_status(package)) || fs::file_size(package) > maxSnapshotBytes) {
        throw std::runtime_error("Expected a Brazil raster archive of at most 256 MiB: " + package.string());
    }
    const ArchiveReader reader(archive_read_new(), archive_read_free);
    if (!reader) throw std::runtime_error("Cannot allocate a Brazil raster archive reader");
    if (archive_read_append_filter(reader.get(), ARCHIVE_FILTER_XZ) != ARCHIVE_OK ||
        archive_read_support_format_tar(reader.get()) != ARCHIVE_OK ||
        archive_read_open_filename(reader.get(), package.c_str(), 64 * 1024) != ARCHIVE_OK) {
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
        fs::path destination;
        if (chartFile(*member)) {
            if (!size || !written.insert(*member).second) {
                throw std::runtime_error("Empty or repeated Brazil raster archive member: " + member->string());
            }
            destination = staging / *member;
        }
        readArchiveMember(reader.get(), static_cast<std::uint64_t>(size), destination, stop);
    }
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
