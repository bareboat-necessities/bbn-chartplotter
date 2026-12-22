/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/noaa_bulk.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "downloader/downloads.hpp"
#include "noaa/noaa_cell.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;

// Publish a cell under the lock that individual downloads also take.
void publishCell(StagedFile& staged, const fs::path& saved, const std::string& id, std::stop_token stop) {
    validateNoaaCellArchive(staged.path(), id, stop);
    CacheLock lock(saved.string() + ".lock", stop);
    // The previous validator belongs to the individual HTTP response.
    fs::remove(httpValidatorFile(saved));
    staged.publish();
    noteRefresh(saved);
}

} // namespace

void cacheNoaaCollection(const fs::path& directory, const std::vector<std::string>& cells,
                         RefreshPolicy policy, bool refresh, const NoaaProgress& progress,
                         std::stop_token stop, const ResourceManager* resources) {
    const auto bundle = directory / "All_ENCs.incoming";
    CacheLock collectionLock(bundle.string() + ".lock", stop);
    // Members of All_ENCs.zip for each cell that needs them.
    std::map<std::string, std::vector<std::size_t>> pending;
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
                pending.try_emplace(id);
                continue;
            }
            progress(++completed, cells.size(), id + ": cached");
        } else {
            pending.try_emplace(id);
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
    // Keep the originating agreement independently of the split cell ZIPs.
    // Ordinary provider downloads can still operate if an older exchange set
    // omitted it. The prepared-pack generator checks the actual notice digest.
    const fs::path agreement = "ENC_ROOT/USERAGREEMENT.TXT";
    const auto terms = directory / "USERAGREEMENT.TXT";
    if (std::ranges::any_of(manifest.files,[&](const auto& entry) { return entry.path==agreement; })) {
        visitChartArchiveFiles(bundle,manifest,{agreement},[&](const auto& entry,const auto& read) {
            if (!entry.size || entry.size > 128*1024)
                throw std::runtime_error("Invalid NOAA exchange-set agreement size");
            std::vector<std::uint8_t> bytes(entry.size);
            std::size_t offset = 0;
            while (offset < bytes.size()) {
                const auto n = read(reinterpret_cast<char*>(bytes.data()+offset),bytes.size()-offset);
                if (!n) throw std::runtime_error("Truncated NOAA exchange-set agreement");
                offset += n;
            }
            publishFile(terms,{bytes});
        },stop,resources);
    } else fs::remove(terms);
    // NOAA groups each base, its numbered updates and supporting files under
    // ENC_ROOT/<cell>/. Copy their compressed data without recompressing it.
    try {
        for (std::size_t i = 0; i < manifest.files.size(); ++i) {
            const auto parent = manifest.files[i].path.parent_path();
            if (parent.parent_path() != "ENC_ROOT") continue;
            if (const auto it = pending.find(parent.filename().string()); it != pending.end()) it->second.push_back(i);
        }
        ChartZipCopier copier(bundle, manifest, stop, resources);
        for (auto it = pending.begin(); it != pending.end();) {
            const auto& [id, files] = *it;
            if (files.empty()) {
                ++it;
                continue;
            }
            const auto saved = directory / (id + ".zip");
            StagedFile staged(saved);
            copier.copy(files, staged.path());
            publishCell(staged, saved, id, stop);
            progress(++completed, cells.size(), id + ": downloaded");
            it = pending.erase(it);
        }
    } catch (...) {
        if (!stop.stop_requested()) discardChartDownload(bundle);
        throw;
    }
    discardChartDownload(bundle);
    if (!pending.empty()) throw std::runtime_error("All_ENCs.zip missing " + std::to_string(pending.size()) +
                                                   " active cells including " + pending.begin()->first);
}

} // namespace chart
