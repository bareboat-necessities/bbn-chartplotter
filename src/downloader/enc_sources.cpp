/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/enc_sources.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t max_download_bytes = 1024ULL * 1024 * 1024;
constexpr std::uint64_t max_extracted_bytes = 2 * max_download_bytes;
constexpr std::size_t max_archive_entries = 100'000;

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
    if (fs::file_size(source) > max_download_bytes) {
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

struct DownloadSink {
    std::FILE* file;
    std::uint64_t bytes_written = 0;
};

std::size_t write_download(char* data, std::size_t size, std::size_t count, void* user_data) {
    auto& sink = *static_cast<DownloadSink*>(user_data);
    // libcurl invokes this callback with size == 1 and bounded chunks.
    const std::size_t bytes = size * count;
    if (bytes > max_download_bytes - sink.bytes_written) {
        return 0;
    }
    const auto written = std::fwrite(data, 1, bytes, sink.file);
    sink.bytes_written += written;
    return written;
}

void download_to(std::string_view url, const fs::path& output) {
    require_https(url);
    static const auto curl_status = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl_status != CURLE_OK) {
        throw std::runtime_error("Cannot initialize libcurl");
    }
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) {
        throw std::runtime_error("Cannot allocate libcurl transfer");
    }
    const auto close_file = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close_file)> file(std::fopen(output.c_str(), "wb"), close_file);
    if (!file) {
        throw std::system_error(errno, std::generic_category(), "open download file");
    }
    const std::string address(url);
    std::array<char, CURL_ERROR_SIZE> error{};
    DownloadSink sink{file.get()};
    curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, error.data());
    curl_easy_setopt(curl.get(), CURLOPT_URL, address.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "chart-experiment2/1.0");
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 300L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(max_download_bytes));
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_download);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &sink);
    const auto status = curl_easy_perform(curl.get());
    if (status != CURLE_OK) {
        const char* reason = error.front() ? error.data() : curl_easy_strerror(status);
        throw std::runtime_error(std::string("Download failed: ") + reason);
    }
    if (sink.bytes_written == 0 || std::fclose(file.release()) != 0) {
        throw std::runtime_error("Download file is empty or could not be written");
    }
}

fs::path safe_member_path(std::string_view name) {
    if (name.empty() || name.find_first_of("\\\r\n") != std::string_view::npos) {
        throw std::runtime_error("Invalid ENC archive member name");
    }
    const fs::path member(name);
    if (member.is_absolute()) {
        throw std::runtime_error("Absolute paths are invalid in an ENC archive");
    }
    fs::path relative;
    for (const auto& component : member) {
        if (component == "..") {
            throw std::runtime_error("Parent paths are invalid in an ENC archive");
        }
        if (!component.empty() && component != ".") {
            relative /= component;
        }
    }
    return relative;
}

std::runtime_error archive_error(struct archive* archive, const char* action) {
    const char* detail = archive_error_string(archive);
    return std::runtime_error(std::string(action) + (detail ? std::string(": ") + detail : ""));
}

std::vector<fs::path> extract_archive(const fs::path& source, const fs::path& destination) {
    using Reader = std::unique_ptr<struct archive, decltype(&archive_read_free)>;
    const Reader archive(archive_read_new(), archive_read_free);
    if (!archive) {
        throw std::runtime_error("Cannot allocate ZIP reader");
    }
    archive_read_support_format_zip(archive.get());
    if (archive_read_open_filename(archive.get(), source.c_str(), 64 * 1024) != ARCHIVE_OK) {
        throw archive_error(archive.get(), "Cannot open ENC ZIP archive");
    }
    std::vector<fs::path> cells;
    std::uint64_t total = 0;
    std::size_t entries = 0;
    std::array<char, 64 * 1024> buffer{};
    for (;;) {
        struct archive_entry* entry = nullptr;
        const auto status = archive_read_next_header(archive.get(), &entry);
        if (status == ARCHIVE_EOF) {
            break;
        }
        if (status != ARCHIVE_OK) {
            throw archive_error(archive.get(), "Cannot read ENC ZIP entry");
        }
        if (++entries > max_archive_entries) {
            throw std::runtime_error("ENC ZIP contains too many entries");
        }
        const char* name = archive_entry_pathname(entry);
        const auto relative = safe_member_path(name ? std::string_view(name) : std::string_view{});
        const auto target = destination / relative;
        const auto type = archive_entry_filetype(entry);
        if (type == AE_IFDIR) {
            fs::create_directories(target);
            continue;
        }
        if (relative.empty() || type != AE_IFREG || archive_entry_hardlink(entry) ||
            archive_entry_symlink(entry) || fs::exists(target)) {
            throw std::runtime_error("Unsafe or duplicate ENC ZIP entry " + relative.string());
        }
        fs::create_directories(target.parent_path());
        std::ofstream out(target, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        for (;;) {
            const auto count = archive_read_data(archive.get(), buffer.data(), buffer.size());
            if (count == 0) {
                break;
            }
            if (count < 0) {
                throw archive_error(archive.get(), "Cannot extract ENC ZIP entry");
            }
            total += static_cast<std::uint64_t>(count);
            if (total > max_extracted_bytes) {
                throw std::runtime_error("ENC ZIP exceeds the 2 GiB extraction limit");
            }
            out.write(buffer.data(), count);
        }
        out.close();
        if (relative.extension() == ".000") {
            cells.push_back(relative);
        }
    }
    if (cells.empty()) {
        throw std::runtime_error("ENC ZIP contains no .000 base cell");
    }
    std::ranges::sort(cells);
    return cells;
}

std::vector<fs::path> cached_cells(const fs::path& snapshot) {
    std::ifstream list(snapshot / ".cells");
    std::vector<fs::path> cells;
    for (std::string name; std::getline(list, name);) {
        const auto member = safe_member_path(name);
        const auto cell = snapshot / "data" / member;
        if (member.extension() != ".000" || !fs::is_regular_file(cell) || cells.size() >= max_archive_entries) {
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
    auto cells = extract_archive(input, extracted / "data");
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
