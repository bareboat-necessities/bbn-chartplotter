/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/noaa_bulk.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "downloader/downloads.hpp"
#include "noaa/noaa_cell.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <array>
#include <map>
#include <memory>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;

class CellZip {
    StagedFile staged_;
    std::unique_ptr<archive, decltype(&archive_write_free)> writer_{archive_write_new(), archive_write_free};

    void check(int status) const {
        if (status == ARCHIVE_OK) return;
        const auto* error = archive_error_string(writer_.get());
        throw std::runtime_error(error ? error : "Cannot write NOAA cell ZIP");
    }

public:
    explicit CellZip(const fs::path& saved) : staged_(saved) {
        if (!writer_) throw std::bad_alloc();
        check(archive_write_set_format_zip(writer_.get()));
        check(archive_write_set_format_option(writer_.get(), "zip", "compression-level", "1"));
        check(archive_write_set_bytes_per_block(writer_.get(), 0));
#ifdef _WIN32
        check(archive_write_open_filename_w(writer_.get(), staged_.path().c_str()));
#else
        check(archive_write_open_filename(writer_.get(), staged_.path().c_str()));
#endif
    }

    void append(const ChartArchiveFile& file, const ChartArchiveRead& read) {
        std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), archive_entry_free);
        if (!entry) throw std::bad_alloc();
        archive_entry_set_pathname(entry.get(), file.path.generic_string().c_str());
        archive_entry_set_filetype(entry.get(), AE_IFREG);
        archive_entry_set_perm(entry.get(), 0644);
        archive_entry_set_size(entry.get(), static_cast<la_int64_t>(file.size));
        check(archive_write_header(writer_.get(), entry.get()));
        std::array<char, 65536> buffer;
        std::uint64_t bytes = 0;
        while (const auto n = read(buffer.data(), buffer.size())) {
            if (archive_write_data(writer_.get(), buffer.data(), n) != static_cast<la_ssize_t>(n))
                throw std::runtime_error("Cannot write " + file.path.string());
            bytes += n;
        }
        if (bytes != file.size) throw std::runtime_error("Incomplete " + file.path.string());
        check(archive_write_finish_entry(writer_.get()));
    }

    void publish(const fs::path& saved, const std::string& id, std::stop_token stop) {
        check(archive_write_close(writer_.get()));
        validateNoaaCellArchive(staged_.path(), id, stop);
        CacheLock lock(saved.string() + ".lock", stop);
        // The previous validator belongs to the individual HTTP response.
        fs::remove(httpValidatorFile(saved));
        staged_.publish();
        noteRefresh(saved);
    }
};

} // namespace

void cacheNoaaCollection(const fs::path& directory, const std::vector<std::string>& cells,
                         RefreshPolicy policy, bool refresh, const NoaaProgress& progress,
                         std::stop_token stop, const ResourceManager* resources) {
    const auto bundle = directory / "All_ENCs.incoming";
    CacheLock collectionLock(bundle.string() + ".lock", stop);
    std::map<std::string, std::size_t> pending;
    std::size_t completed = 0;
    for (const auto& cell : cells) {
        if (stop.stop_requested()) return;
        const auto id = normalizeNoaaCell(cell);
        const auto saved = directory / (id + ".zip");
        if (fs::is_regular_file(saved) && !(refresh && policy.manualSince == RefreshTime{}) &&
            !readRefreshStatus(saved).due(policy, refreshNow())) {
            try {
                validateNoaaCellArchive(saved, id, stop);
            } catch (const std::runtime_error&) {
                pending.emplace(id, 0);
                continue;
            }
            progress(++completed, cells.size(), id + ": cached");
        } else {
            pending.emplace(id, 0);
        }
    }
    if (pending.empty() || stop.stop_requested()) return;

    ChartArchiveManifest manifest;
    // A crash during import can leave a complete download. Reuse it only
    // for a normal resume, never to satisfy an explicit update request.
    if (!refresh && policy.maxAge.count() == 0 && policy.manualSince == RefreshTime{} &&
        fs::is_regular_file(fs::symlink_status(bundle))) {
        try {
            manifest = readNoaaNationalManifest(bundle, stop, resources);
        } catch (const std::runtime_error&) {
            if (stop.stop_requested()) return;
            discardChartDownload(bundle);
        }
    }
    if (manifest.files.empty()) {
        progress(0, 0, "Downloading All_ENCs.zip");
        std::uint64_t reported = 0;
        downloadChartPackage("https://charts.noaa.gov/ENCs/All_ENCs.zip", bundle, maxEncArchiveBytes,
            [&](const fs::path& path) { manifest = readNoaaNationalManifest(path, stop, resources); },
            stop, {}, 7200, resources, [&](std::uint64_t bytes, std::uint64_t) {
                if (bytes >= reported + (16ULL << 20)) {
                    reported = bytes;
                    progress(0, 0, "All_ENCs.zip " + std::to_string(bytes >> 20) + " MiB");
                }
            }, true);
    }
    // NOAA groups each base, its numbered updates and supporting files under
    // ENC_ROOT/<cell>/. Count first so an interrupted group is never published.
    const auto group = [&](const fs::path& path) {
        const auto parent = path.parent_path();
        return parent.parent_path() == "ENC_ROOT" ? pending.find(parent.filename().string()) : pending.end();
    };
    try {
        for (const auto& file : manifest.files) {
            if (auto it = group(file.path); it != pending.end()) ++it->second;
        }
        std::unique_ptr<CellZip> output;
        std::string current;
        visitChartArchiveFiles(bundle, manifest, {}, [&](const ChartArchiveFile& file, const ChartArchiveRead& read) {
            const auto it = group(file.path);
            if (it == pending.end()) return;
            const auto& id = it->first;
            const auto saved = directory / (id + ".zip");
            if (!output) {
                current = id;
                output = std::make_unique<CellZip>(saved);
            }
            if (current != id) throw std::runtime_error("Interleaved NOAA cell directories in All_ENCs.zip");
            output->append(file, read);
            if (--it->second == 0) {
                output->publish(saved, id, stop);
                output.reset();
                progress(++completed, cells.size(), id + ": downloaded");
                pending.erase(it);
            }
        }, stop, resources);
    } catch (...) {
        if (!stop.stop_requested()) discardChartDownload(bundle);
        throw;
    }
    discardChartDownload(bundle);
    if (!pending.empty()) throw std::runtime_error("All_ENCs.zip missing " + std::to_string(pending.size()) +
                                                   " active cells including " + pending.begin()->first);
}

} // namespace chart
