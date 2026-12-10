/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/enc_sources.hpp"

#include "downloader/enc_archive.hpp"
#include "downloader/http_fetch.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t maxExtractedBytes = 2 * maxEncArchiveBytes;

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(const fs::path& parent) {
        fs::create_directories(parent);
        auto pattern = (parent / ".enc-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::system_error(errno, std::generic_category(), "create ENC staging directory");
        }
        path_ = pattern;
    }

    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path_, error);
    }

    [[nodiscard]] const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

class CacheKey {
public:
    void add(std::string_view bytes) {
        for (const unsigned char byte : bytes) {
            value_ ^= byte;
            value_ *= 1099511628211ULL;
        }
    }

    [[nodiscard]] std::string hex() const {
        std::ostringstream out;
        out << std::hex << std::setfill('0') << std::setw(16) << value_;
        return out.str();
    }

private:
    std::uint64_t value_ = 14695981039346656037ULL;
};

bool valid_key(std::string_view key) {
    return key.size() == 16 && key.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::string archive_key(const fs::path& source) {
    if (fs::file_size(source) > maxEncArchiveBytes) {
        throw std::runtime_error("ENC exchange set exceeds the 1 GiB archive limit");
    }
    std::ifstream input(source, std::ios::binary);
    std::array<char, 64 * 1024> buffer{};
    CacheKey key;
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        key.add({buffer.data(), static_cast<std::size_t>(input.gcount())});
    }
    if (!input.eof()) {
        throw std::runtime_error("Cannot read ENC archive " + source.string());
    }
    return key.hex();
}

void require_https(std::string_view url) {
    if (!url.starts_with("https://") || url.find('\0') != std::string_view::npos) {
        throw std::runtime_error("ENC downloads require an HTTPS URL");
    }
}

void download_to(std::string_view url, const fs::path& output) {
    require_https(url);
    HttpFetchOptions options;
    options.lowSpeedSeconds = 20;
    HttpFetchResult result;
    fetchHttps(std::string(url), output, maxEncArchiveBytes, {}, options, result);
    if (!result.bytes) throw std::runtime_error("Downloaded file is empty");
}

std::vector<fs::path> cached_cells(const fs::path& snapshot) {
    std::ifstream list(snapshot / ".cells");
    std::vector<fs::path> cells;
    for (std::string name; std::getline(list, name);) {
        const auto member = chartArchiveMemberPath(name);
        if (!member || member->extension() != ".000") return {};
        const auto cell = snapshot / "data" / *member;
        if (!fs::is_regular_file(cell) || cells.size() >= maxChartArchiveEntries) {
            return {};
        }
        cells.push_back(cell);
    }
    if (!list.eof()) {
        return {};
    }
    return cells;
}

void publish_text(const fs::path& target, std::string_view content) {
    TemporaryDirectory staging(target.parent_path());
    const auto temporary = staging.path() / "text";
    std::ofstream out(temporary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << content;
    out.close();
    fs::rename(temporary, target);
}

std::vector<fs::path> prepare_archive(const fs::path& input, const fs::path& parent, const std::string& key) {
    const auto snapshot = parent / key;
    if (auto cells = cached_cells(snapshot); !cells.empty()) {
        return cells;
    }
    TemporaryDirectory staging(parent);
    const auto extracted = staging.path() / "snapshot";
    auto archive = readChartArchiveManifest(input, {}, maxExtractedBytes);
    std::vector<fs::path> cells;
    for (const auto& file : archive.files) {
        if (file.path.extension() == ".000") cells.push_back(file.path);
    }
    if (cells.empty()) throw std::runtime_error("ENC exchange set contains no .000 base cells");
    fs::create_directory(extracted);
    extractChartArchiveFiles(input, archive, extracted / "data");
    std::ofstream manifest(extracted / ".cells");
    manifest.exceptions(std::ios::failbit | std::ios::badbit);
    for (const auto& cell : cells) {
        manifest << cell.generic_string() << '\n';
    }
    manifest.close();
    std::error_code rename_error;
    fs::rename(extracted, snapshot, rename_error);
    if (rename_error) {
        // Another process may have published the same content while we extracted it.
        if (auto published = cached_cells(snapshot); !published.empty()) {
            return published;
        }
        throw std::system_error(rename_error, "publish ENC archive cache");
    }
    for (auto& cell : cells) {
        cell = snapshot / "data" / cell;
    }
    return cells;
}

fs::path single_cell(std::vector<fs::path> cells) {
    if (cells.size() != 1) {
        throw std::runtime_error("ENC exchange set contains multiple base cells; select an individual .000 file");
    }
    return std::move(cells.front());
}

}  // namespace

void download_file(std::string_view url, const fs::path& destination) {
    const auto parent = destination.has_parent_path() ? destination.parent_path() : fs::path(".");
    TemporaryDirectory staging(parent);
    const auto temporary = staging.path() / "download";
    download_to(url, temporary);
    fs::rename(temporary, destination);
}

std::vector<fs::path> prepare_enc_sources(const fs::path& input, const fs::path& source_cache) {
    const auto source = fs::canonical(input);
    if (!fs::is_regular_file(source)) {
        throw std::runtime_error("ENC source must be a .000 base cell or a ZIP exchange set");
    }
    if (source.extension() == ".000") {
        return {source};
    }
    return prepare_archive(source, source_cache / "archives", archive_key(source));
}

fs::path prepare_enc_source(const fs::path& input, const fs::path& source_cache) {
    return single_cell(prepare_enc_sources(input, source_cache));
}

std::vector<fs::path> download_enc_sources(
    std::string_view url, const fs::path& source_cache, bool refresh, bool offline) {
    require_https(url);
    CacheKey url_key;
    url_key.add(url);
    const auto receipt = source_cache / "urls" / url_key.hex();
    const auto snapshots = source_cache / "archives";
    if (!refresh || offline) {
        std::ifstream file(receipt);
        std::string key;
        if (std::getline(file, key) && valid_key(key)) {
            if (auto cells = cached_cells(snapshots / key); !cells.empty()) {
                return cells;
            }
        }
    }
    if (offline) {
        throw std::runtime_error("ENC source is absent from the offline cache; download it while online first");
    }
    TemporaryDirectory staging(source_cache);
    const auto archive = staging.path() / "source.zip";
    download_to(url, archive);
    const auto key = archive_key(archive);
    auto cells = prepare_archive(archive, snapshots, key);
    publish_text(receipt, key + '\n');
    return cells;
}

fs::path download_enc_url(std::string_view url, const fs::path& source_cache, bool refresh, bool offline) {
    return single_cell(download_enc_sources(url, source_cache, refresh, offline));
}

fs::path download_noaa_cell(std::string_view cell, const fs::path& source_cache, bool refresh, bool offline) {
    std::string name(cell);
    for (auto& ch : name) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - ('a' - 'A'));
        }
    }
    if (name.size() != 8 || !name.starts_with("US") || name[2] < '1' || name[2] > '6' ||
        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos) {
        throw std::runtime_error("Expected an eight-character NOAA ENC cell identifier such as US1GLBCF");
    }
    auto cells = download_enc_sources("https://charts.noaa.gov/ENCs/" + name + ".zip", source_cache, refresh, offline);
    const auto match = std::ranges::find_if(cells, [&name](const fs::path& path) { return path.stem() == name; });
    if (match == cells.end()) {
        throw std::runtime_error("The NOAA exchange set did not contain cell " + name);
    }
    return *match;
}

}  // namespace chart
