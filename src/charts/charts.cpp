/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/preparation_profile.hpp"
#include "platform/files.hpp"
#include "charts/charts.hpp"
#include "charts/supporting_text.hpp"
#include "charts/cache.hpp"
#include "charts/cached_preparation.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "core/coordinates.hpp"
#include "core/raster.hpp"
#include "downloader/downloads.hpp"
#include "downloader/noaa_bulk.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "downloader/osea_catalog.hpp"
#include <osea/reader.hpp>
#include "enc/catalogue.hpp"
#include "enc/s57_slices.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "enc/osea.hpp"
#include "enc/portrayal_sqlite.hpp"
#include "noaa/catalogue_refresh.hpp"
#include "noaa/noaa_cell.hpp"
#include "portrayal/area_geometry_cache.hpp"
#include "portrayal/enc.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "raster/raster_generation.hpp"
#include "raster/raster_tile_cache.hpp"
#include "scheduler/job_window.hpp"
#include "scheduler/resource_manager.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "cache/cache_paths.hpp"
#include "cache/source_fingerprint.hpp"

#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif

#include <cpl_error.h>
#include <cpl_string.h>
#include <cpl_vsi.h>

#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#ifdef __linux__
#include <sys/utsname.h>
#include <cstdio>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <syncstream>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t preparationWorkspaceBytes = 8 * 1024 * 1024;
constexpr std::size_t smallS57DecoderLimit = 64 * 1024 * 1024;
constexpr std::size_t s57SpoolOverhead = 2 * 1024 * 1024;

void checkStop(const std::stop_token& stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("Chart preparation canceled");
    }
}

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(const fs::path& parent) {
        auto pattern = (parent / ".staging-XXXXXX").string();
        if (chart::platform::mkdtemp(pattern.data()) == nullptr) {
            throw std::system_error(errno, std::generic_category(), "Create staging directory");
        }
        path_ = std::move(pattern);
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

class ChartMemoryLimit : public ResourcePressure {
public:
    explicit ChartMemoryLimit(const std::string& source)
        : ResourcePressure("Degraded chart coverage: managed CPU budget exceeded for " + source) {}
};

bool memoryLimited(const std::exception_ptr& error) {
    if (!error) return false;
    try {
        std::rethrow_exception(error);
    } catch (const ResourcePressure&) {
        return true;
    } catch (...) {
        return false;
    }
}

struct PreparationResult {
    std::optional<Chart> chart{};
    std::exception_ptr error{};
    bool warmed{};
    bool downloadFailed{};
    std::string refreshFailure{};
};

using PreparationBatch = JobWindow<PreparationResult>;

void observeLifecycle(InventoryStore& inventory, const InventoryGenerationKey& key,
                      const InventoryObservation& state) {
    try {
        inventory.recordState(key, state);
    } catch (const std::exception& failure) {
        std::osyncstream(std::cerr) << key.identity << " lifecycle: " << failure.what() << '\n';
    }
}

// A refresh downloads into <cell>.refresh beside the cached archive, under the
// cell's lock. An interrupted transfer leaves its partial file there for the
// next refresh to resume. An archive staged there is removed unless committed.
class RefreshStaging {
public:
    RefreshStaging(const fs::path& directory, const std::string& id)
        : path_(directory / (id + ".refresh")), archive_(path_ / (id + ".zip")) {
        fs::create_directories(path_);
    }
    ~RefreshStaging() {
        discardChartDownload(archive_);
        // Succeeds only once no partial download remains.
        std::error_code ignored;
        fs::remove(path_, ignored);
    }
    RefreshStaging(const RefreshStaging&) = delete;
    RefreshStaging& operator=(const RefreshStaging&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
    fs::path archive_;
};

struct StagedNoaaCell {
    // A conditional refresh returns the cached archive if NOAA has not
    // changed it. Replacing a damaged archive downloads it whole.
    StagedNoaaCell(const fs::path& directory, const std::string& id, std::shared_ptr<CacheLock> held,
                   std::stop_token stop, bool conditional)
        : lock(std::move(held)), staging(directory, id),
          archive(downloadNoaaCell(id, staging.path(), true, stop,
                                   conditional ? directory / (id + ".zip") : fs::path{})) {}

    // Declared first, so the lock is released after the staging directory is cleaned.
    std::shared_ptr<CacheLock> lock;
    RefreshStaging staging;
    fs::path archive;
};

const ProviderCell* remoteProviderCell(const ChartSources& sources, const std::string& id) {
    if (!sources.providerCatalogue) return nullptr;
    const auto found = sources.providerCatalogue->find(id);
    return found == sources.providerCatalogue->end() ? nullptr : &found->second;
}

fs::path remoteArchive(const ChartSources& sources, const std::string& id) {
    if (const auto* provider = remoteProviderCell(sources, id)) {
        return providerPackagePath(sources.cacheDirectory, *provider);
    }
    return sources.cacheDirectory / "noaa" / (normalizeNoaaCell(id) + ".zip");
}

std::string cachedPackageVersion(const fs::path& path) {
    std::ifstream version(path.string() + ".version");
    std::array<char, 4096> installed{};
    return version.getline(installed.data(), installed.size()) ? std::string(installed.data()) : std::string{};
}

bool advertisedPackageVersion(const fs::path& path, const ProviderCell& source) {
    const auto installed = cachedPackageVersion(path);
    return !installed.empty() && installed == (source.osea ? source.archiveId() : source.packageVersion);
}

void writePackageVersion(const fs::path& path, const ProviderCell& cell) {
    const auto& version = cell.osea ? cell.archiveId() : cell.packageVersion;
    const auto handle = std::span(reinterpret_cast<const std::uint8_t*>(version.data()), version.size());
    publishFile(path.string() + ".version", {handle});
}

struct OriginTransfers {
    std::mutex mutex;
    std::condition_variable_any changed;
    std::unordered_map<std::string, unsigned> count;
};

class OriginTransfer {
public:
    OriginTransfer(std::string_view url, unsigned maximum, std::stop_token stop)
        : origin_(url.substr(0, url.find('/', std::string_view("https://").size()))) {
        std::unique_lock lock(transfers_.mutex);
        if (!transfers_.changed.wait(lock, stop, [&] {
                const auto found = transfers_.count.find(origin_);
                return found == transfers_.count.end() || found->second < maximum;
            })) checkStop(stop);
        checkStop(stop);
        ++transfers_.count[origin_];
    }
    ~OriginTransfer() {
        const std::lock_guard lock(transfers_.mutex);
        if (--transfers_.count.at(origin_) == 0) transfers_.count.erase(origin_);
        transfers_.changed.notify_all();
    }
    OriginTransfer(const OriginTransfer&) = delete;
    OriginTransfer& operator=(const OriginTransfer&) = delete;

private:
    static inline OriginTransfers transfers_;
    std::string origin_;
};

struct DownloadResult {
    std::shared_ptr<const StagedNoaaCell> staged;
    std::exception_ptr error;
    bool checked{};
    bool downloadedAlias{};
    std::string refreshFailure;
};

// Network operations run separately from the shared CPU workers. Refreshes
// retain their cell lock and a private ZIP until preparation commits it.
class RemoteDownloads {
public:
    // Downloads run at most `ahead` cells beyond those delivered. A null
    // preparation consumer commits complete archives directly into the cache.
    RemoteDownloads(const ChartSources& sources, const std::vector<std::string>& cells, std::size_t ahead,
                  PreparationBatch* preparation, Priority priority, std::stop_token stop,
                  CellCancellation* skip = nullptr, bool verifyCached = false)
        : sources_(sources), directory_(sources.cacheDirectory / "noaa"), cells_(cells), preparation_(preparation), skip_(skip),
          parentStop_(stop, [this] { cancellation_.request_stop(); }),
          policy_(sources.cellRefresh), refresh_(sources.refresh), offline_(sources.offline),
          verifyCached_(verifyCached), resources_(sources.resources), priority_(priority), order_(cells.size()) {
        std::iota(order_.begin(), order_.end(), std::size_t{0});
        if (offline_) return;
        if (preparation_) inventory_.emplace(sources.cacheDirectory / "chart-inventory.sqlite");
        if (inventory_ && !refresh_ && !sources.refreshCachedCells) {
            const auto cold = std::stable_partition(order_.begin(), order_.end(), [&](std::size_t index) {
                checkStop(stop);
                const auto& id = cells_[index];
                const auto* provider = remoteProviderCell(sources_, id);
                std::error_code error;
                if ((provider && provider->installedOnly()) || fs::is_regular_file(remoteArchive(sources_, id), error)) {
                    return true;
                }
                const auto installed = inventory_->active("installed", id, /*includeCoverage=*/false);
                return installed && !installed->generationManifest.empty();
            });
            localCount_ = static_cast<std::size_t>(cold - order_.begin());
        }
        next_ = localCount_;
        limit_ = std::min(localCount_ + ahead, cells.size());
        // Keep one worker available to replace a corrupt local archive.
        auto count = std::min<std::size_t>(std::max(1u, sources.downloadJobs),
                                           std::max<std::size_t>(1, cells.size() - localCount_));
        // Keep Peru's ranked visible queue in order. Starting more workers
        // than the origin admits can otherwise put distant sheets first.
        if (!cells.empty() && std::ranges::all_of(cells, [](const auto& id) { return id.starts_with("peru:"); })) {
            count = std::min<std::size_t>(count, chartProvider(ChartProvider::peru).perOrigin);
        }
        // All OSEA packs share an origin. Dispatch the ranked queue directly
        // into its available slots. Extra workers racing for the origin lock
        // can otherwise download every light-only neighbour before the centre.
        if (preparation_ && priority == Priority::visibleChart && sources.meshRequest.viewport &&
            std::ranges::all_of(cells, isCommunityChart)) {
            count = std::min<std::size_t>(count, chartProvider(ChartProvider::openseamap).perOrigin);
        }
        workers_.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            workers_.emplace_back([this](std::stop_token stop) { download(stop); });
        }
    }
    ~RemoteDownloads() { cancellation_.request_stop(); }

    std::size_t originalIndex(std::size_t index) const { return order_[index]; }
    const std::string& cell(std::size_t index) const { return cells_[originalIndex(index)]; }

    std::optional<DownloadResult> take(std::size_t index, bool replacement) {
        if (offline_ || (index < localCount_ && !replacement)) return DownloadResult{};
        const std::lock_guard lock(mutex_);
        auto result = results_.extract(index);
        if (result.empty()) return std::nullopt;
        return std::move(result.mapped());
    }

    std::optional<std::pair<std::size_t, DownloadResult>> takeNext(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        if (!changed_.wait(lock, stop, [&] { return !results_.empty(); }) || stop.stop_requested()) return {};
        auto result = results_.extract(results_.begin());
        return std::pair{originalIndex(result.key()), std::move(result.mapped())};
    }

    void advance(std::size_t index) {
        if (offline_ || index < localCount_) return;
        const std::lock_guard lock(mutex_);
        limit_ = std::min(limit_ + 1, cells_.size());
        changed_.notify_all();
    }

    void replace(std::size_t index) {
        const std::lock_guard lock(mutex_);
        retries_.push_back(index);
        changed_.notify_one();
    }

private:
    void completed(std::size_t index, DownloadResult result) {
        {
            const std::lock_guard lock(mutex_);
            results_.insert_or_assign(index, std::move(result));
        }
        if (preparation_) preparation_->wake();
        else changed_.notify_all();
    }

    struct PackageTransfer {
        PackageTransfer(CellCancellation* cancellation, const std::string& cell)
            : cancellation(cancellation), cell(cell) {
            if (cancellation) cancellation->setPackageTransferring(cell, true);
        }
        ~PackageTransfer() {
            if (cancellation) cancellation->setPackageTransferring(cell, false);
        }
        PackageTransfer(const PackageTransfer&) = delete;
        PackageTransfer& operator=(const PackageTransfer&) = delete;

        CellCancellation* cancellation;
        const std::string& cell;
    };

    void download(std::stop_token stop) {
        HttpFetchSession connections;
        const std::stop_callback cancel(stop, [this] { cancellation_.request_stop(); });
        const auto token = cancellation_.get_token();
        for (;;) {
            std::size_t index;
            bool refresh = refresh_;
            bool replace = false;
            {
                std::unique_lock lock(mutex_);
                if (!changed_.wait(lock, token, [&] { return !retries_.empty() || next_ < limit_; })) return;
                if (token.stop_requested()) return;
                if (retries_.empty()) {
                    index = next_++;
                } else {
                    index = retries_.front();
                    retries_.pop_front();
                    refresh = true;
                    replace = true;
                }
            }
            DownloadResult result;
            const auto& cell = this->cell(index);
            const auto trace = [&](std::string_view stage) {
                if (sources_.profilePreparation)
                    std::osyncstream(std::cerr) << "Chart acquisition " << cell << " | " << stage << std::endl;
            };
            trace("queued");
            const auto* provider = remoteProviderCell(sources_, cell);
            if ((skip_ && skip_->cancelled(cell)) ||
                (provider && (provider->installedOnly() || provider->packageSource == PackageSource::cachedArchive))) {
                // No transfer is needed for installed charts or retained local archives.
                completed(index, std::move(result));
                continue;
            }
            const auto saved = remoteArchive(sources_, cell);
            const InventoryGenerationKey attempt{"installed", cell, {}};
            const auto observe = [&](InventoryObservation state) {
                if (inventory_) observeLifecycle(*inventory_, attempt, state);
            };
            bool startedTransfer = false;
            // Serialize failure reporting with the next process's transfer.
            std::shared_ptr<CacheLock> sourceLock;
            std::stop_source either;
            const std::stop_callback batchStop(token, [&either] { either.request_stop(); });
            const std::stop_callback transferStop(skip_ ? skip_->transferToken(cell) : std::stop_token{},
                                                 [&either] { either.request_stop(); });
            const auto cellToken = either.get_token();
            if (provider && provider->snapshotOnly()) {
                try {
                    if (!fs::is_regular_file(saved)) {
                        const PackageTransfer transferring(skip_, cell);
                        if (!preparation_) {
                            const bool cached = hasCachedBrazilRasterSnapshot(sources_.cacheDirectory);
                            (void)downloadBrazilRasterSnapshot(sources_.cacheDirectory, cellToken, resources_.get());
                            result.downloadedAlias = !cached;
                        } else if (priority_ == Priority::visibleChart) {
                            installBrazilRasterSnapshotSheet(sources_.cacheDirectory, provider->cell,
                                                             resources_.get(), cellToken, false);
                        }
                    }
                } catch (...) {
                    result.error = std::current_exception();
                }
                completed(index, std::move(result));
                continue;
            }
            try {
                checkStop(cellToken);
                fs::create_directories(saved.parent_path());
                trace("waiting for cache lock");
                sourceLock = std::make_shared<CacheLock>(saved.string() + ".lock", cellToken);
                trace("cache lock acquired");
                ResourceReservation transfer;
                if (resources_) {
                    auto charge = resources_->reserve(ResourceKind::download, 256 * 1024, cellToken, priority_,
                                                       std::chrono::milliseconds(350));
                    checkStop(cellToken);
                    if (!charge) throw ChartMemoryLimit(cell);
                    transfer = std::move(*charge);
                }
                const bool existed = fs::is_regular_file(saved);
                const auto status = readRefreshStatus(saved);
                const bool newPackage = provider && !advertisedPackageVersion(saved, *provider);
                const bool retryPackage = status.failure.empty() || refreshNow() - status.lastAttempt >= policy_.retryAfter;
                // Immutable pack names change with their contents. Refresh
                // the catalog without transferring a shared pack per tile.
                const bool immutable = provider && provider->osea;
                bool repair = immutable && existed && !replace && fs::file_size(saved) != provider->downloadBytes();
                if (existed && !replace && !repair && (verifyCached_ || (immutable && refresh && !preparation_))) {
                    try {
                        if (immutable) validateOseaPack(saved, *provider, cellToken);
                        else if (!provider) validateNoaaCellArchive(saved, cell, cellToken);
                    } catch (const std::runtime_error&) {
                        checkStop(cellToken);
                        repair = true;
                    }
                }
                const bool refreshDue = existed && (replace || repair || (!immutable && sources_.refreshCachedCells &&
                    ((refresh && policy_.manualSince == RefreshTime{}) || status.due(policy_, refreshNow()) ||
                     (newPackage && retryPackage))));
                if (provider && !existed && !retryPackage && !replace) {
                    throw std::runtime_error(status.failure);
                }
                bool changedPackage = false;
                if (refreshDue || !existed) {
                    observe({SourceAvailability::pending});
                    observe({SourceAvailability::downloading});
                    startedTransfer = true;
                }
                if (provider && startedTransfer) {
                    const auto& descriptor = chartProvider(provider->provider);
                    const OriginTransfer origin(provider->downloadUrl(), descriptor.perOrigin, cellToken);
                    const auto incoming = saved.parent_path() /
                        (provider->archiveId() + ".incoming" + std::string(descriptor.archiveExtension));
                    const PackageTransfer transferring(skip_, cell);
                    const auto downloaded = downloadChartPackage(provider->downloadUrl(), incoming, descriptor.transferLimit,
                        [&](const fs::path& path) {
                            if (descriptor.profile == ProductProfile::osea) {
                                validateOseaPack(path, *provider, cellToken);
                                return;
                            }
                            if (descriptor.profile == ProductProfile::rasterBsb) {
                                validateRasterPackage(path, cellToken, resources_.get());
                                return;
                            }
                            const auto members = listEncArchiveCells(path, cellToken, maxChartArchiveExpandedBytes, resources_.get());
                            if (std::ranges::count_if(members, [&](const auto& base) {
                                    return base.stem() == provider->cell;
                                }) != 1) {
                                throw std::runtime_error("Chart package must contain exactly one base for " + cell);
                            }
                        }, cellToken, replace || repair || newPackage ? fs::path{} : saved);
                    changedPackage = downloaded != saved;
                    commitChartDownload(downloaded, saved);
                    writePackageVersion(saved, *provider);
                    noteRefresh(saved);
                } else if (!provider && refreshDue) {
                    const OriginTransfer origin("https://www.charts.noaa.gov", chartProvider(ChartProvider::noaa).perOrigin, cellToken);
                    result.checked = true;
                    result.staged = std::make_shared<StagedNoaaCell>(directory_, cell, sourceLock, cellToken, !replace && !repair);
                } else if (!provider) {
                    // Keep the first validated download if movement cancels preparation.
                    result.checked = !existed;
                    if (!existed) {
                        const OriginTransfer origin("https://www.charts.noaa.gov",
                                                    chartProvider(ChartProvider::noaa).perOrigin, cellToken);
                        const PackageTransfer transferring(skip_, cell);
                        trace("downloading and validating NOAA ZIP");
                        downloadNoaaCell(cell, directory_, false, cellToken);
                        trace("NOAA ZIP published");
                    }
                    result.downloadedAlias = !existed;
                }
                if (!preparation_) {
                    if (result.staged) {
                        result.downloadedAlias = result.staged->archive != saved;
                        commitChartDownload(result.staged->archive, saved);
                        result.staged.reset();
                    }
                    if (provider) result.downloadedAlias = changedPackage;
                    else if (result.checked) noteRefresh(saved);
                }
                if (inventory_ && startedTransfer) {
                    const auto path = result.staged ? result.staged->archive : saved;
                    std::error_code error;
                    const auto bytes = fs::file_size(path, error);
                    observe({SourceAvailability::local, {}, {}, saved.lexically_relative(sources_.cacheDirectory),
                             error ? 0 : bytes});
                    const bool changed = changedPackage || (result.staged && result.staged->archive != saved);
                    if (!changed && provider && provider->provider == ChartProvider::peru) {
                        observe({SourceFreshness::publisherCurrencyUnknown, {},
                                 "The publisher catalogue does not report chart currency"});
                    } else {
                        observe({changed ? SourceFreshness::updateAvailable : SourceFreshness::current});
                    }
                }
            } catch (const std::exception& failure) {
                // Local memory contention must not start a publisher retry
                // cooldown for an otherwise valid package.
                const bool cancelled = cellToken.stop_requested() || memoryLimited(std::current_exception());
                if (startedTransfer) {
                    std::error_code error;
                    const auto availability = fs::is_regular_file(saved, error) ? SourceAvailability::local :
                        cancelled ? SourceAvailability::missing : SourceAvailability::failed;
                    observe({availability, {}, failure.what()});
                    const auto retry = cancelled ? 0 : (refreshNow() + policy_.retryAfter).time_since_epoch().count();
                    observe({cancelled ? SourceFreshness::cancelled : SourceFreshness::failed,
                             {}, failure.what(), {}, 0, retry});
                }
                std::error_code ignored;
                if ((result.checked || (provider && startedTransfer)) && !cancelled) {
                    noteRefresh(saved, failure.what());
                }
                if ((result.checked || provider) && !replace && fs::is_regular_file(saved, ignored)) {
                    result.refreshFailure = failure.what();
                } else {
                    result.error = std::current_exception();
                }
            }
            sourceLock.reset();
            trace("transfer finished");
            completed(index, std::move(result));
        }
    }

    const ChartSources& sources_;
    const fs::path directory_;
    const std::vector<std::string>& cells_;
    PreparationBatch* preparation_;
    CellCancellation* skip_;
    std::stop_source cancellation_;
    std::stop_callback<std::function<void()>> parentStop_;
    RefreshPolicy policy_;
    const bool refresh_;
    const bool offline_;
    const bool verifyCached_;
    std::shared_ptr<ResourceManager> resources_;
    Priority priority_;
    std::vector<std::size_t> order_;
    std::size_t localCount_{};
    std::size_t limit_{};
    std::size_t next_{};
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<std::size_t> retries_;
    std::unordered_map<std::size_t, DownloadResult> results_;
    std::optional<InventoryStore> inventory_;
    std::vector<std::jthread> workers_;
};

std::optional<Chart> cachedChart(const fs::path& file, const ResourceManager* resources, std::stop_token stop,
                                const ChartMeshRequest& request, ResourceReservation* preparation) {
    if (!fs::exists(file)) {
        return std::nullopt;
    }
    try {
        const auto read = [&](std::optional<Bounds> region, std::size_t margin = 0) {
            return readCache(file, resources, stop, {.region = region, .residentLimit = request.residentLimit,
                .metadataOnly = request.metadataOnly, .verifyFrames = request.verifyFrames, .preparation = preparation,
                .panMarginBytes = margin});
        };
        auto chart = [&] {
            if (request.metadataOnly || !request.viewport) return read(std::nullopt);
            const auto& view = *request.viewport;
            try {
                return read(view.preferred, request.vectorReadAhead ?
                    std::min<std::size_t>(request.residentLimit / 32, 8 * 1024 * 1024) : 0);
            } catch (const ResourcePressure&) {
                checkStop(stop);
                if (view.required == view.preferred) throw;
                return read(view.required);
            }
        }();
        markCacheEntryUsed(file);
        return chart;
    } catch (const ResourcePressure&) {
        checkStop(stop);
        throw;
    } catch (const std::exception& error) {
        checkStop(stop);
        std::osyncstream(std::cerr) << file << ": " << error.what() << "\nRebuilding chart cache\n";
        return std::nullopt;
    }
}

std::vector<fs::path> localCellUpdates(const fs::path& base) {
    std::vector<fs::path> inputs;
    const auto parent = base.has_parent_path() ? base.parent_path() : fs::path{"."};
    for (const auto& item : fs::directory_iterator(parent)) {
        const auto extension = item.path().extension().string();
        const bool update = item.path().stem() == base.stem() && extension.size() == 4 &&
            extension.find_first_not_of("0123456789", 1) == std::string::npos;
        // Supporting filenames can differ from the base cell's stem. Retain
        // regular sibling documents with the cell and its numbered updates.
        const bool support = isChartSupportFile(item.path());
        if ((update && item.is_regular_file()) || (support && fs::is_regular_file(item.symlink_status()))) {
            inputs.push_back(item.path());
        }
    }
    std::ranges::sort(inputs);
    return inputs;
}

bool simplifiedSymbols(const NativePortrayalOptions& portrayal) {
    return portrayal.simplified_symbols.value_or(false);
}

std::string portrayalKey(const NativePortrayalOptions& portrayal, std::string_view layoutDigest,
                         std::stop_token stop) {
    std::ostringstream key;
    key.imbue(std::locale::classic());
    key.precision(std::numeric_limits<double>::max_digits10);
    key << layoutDigest;
    // Only catalogue meshes used baked-in widths. Basic safety variants
    // must keep their original cache keys.
    if (!layoutDigest.empty()) key << ":bounded-pens-v2";
    const auto append = [&](const auto& value) {
        key << ':';
        if (value) {
            key << *value;
        }
    };
    append(portrayal.safety_depth);
    append(portrayal.safety_contour);
    append(portrayal.shallow_contour);
    append(portrayal.deep_contour);
    append(portrayal.two_shades);
    append(portrayal.shallow_pattern);
    append(portrayal.show_contour_labels);
    // Key the effective style so default renders share explicit traditional meshes.
    key << ':' << simplifiedSymbols(portrayal);
    append(portrayal.plain_boundaries);
    append(portrayal.data_quality);
    append(portrayal.shallow_water_dangers);
    if (portrayal.date_range) {
        key << ':' << portrayal.date_range->first.time_since_epoch().count()
            << ',' << portrayal.date_range->last.time_since_epoch().count();
    }
    if (portrayal.labelScale != 100) key << ":labels=" << portrayal.labelScale;
    return fingerprintSources({}, stop, key.str());
}

bool chartOneCell(const fs::path& path) {
    auto stem = path.stem().string();
    for (auto& character : stem) {
        if (character >= 'a' && character <= 'z') {
            character = static_cast<char>(character - 'a' + 'A');
        }
    }
    return stem == "AA4C1XMS" || (stem.size() == 8 && stem.starts_with("AA5C1"));
}

PortrayalSettings settingsFor(const NativePortrayalOptions& options, const fs::path& path) {
    PortrayalSettings settings;
    settings.chart_one = chartOneCell(path);
    settings.safety_depth = options.safety_depth.value_or(settings.chart_one ? 8.0 : settings.safety_depth);
    settings.safety_contour = options.safety_contour.value_or(settings.chart_one ? 10.0 : settings.safety_contour);
    settings.shallow_contour = options.shallow_contour.value_or(
        std::min(settings.shallow_contour, settings.safety_contour));
    settings.deep_contour = options.deep_contour.value_or(
        std::max(settings.deep_contour, settings.safety_contour));
    settings.two_shades = options.two_shades.value_or(!settings.chart_one);
    settings.shallow_pattern = options.shallow_pattern.value_or(false);
    settings.show_contour_labels = options.show_contour_labels.value_or(settings.chart_one);
    settings.simplified_symbols = simplifiedSymbols(options);
    settings.plain_boundaries = options.plain_boundaries.value_or(!settings.chart_one);
    settings.data_quality = options.data_quality;
    settings.shallow_water_dangers = options.shallow_water_dangers.value_or(false);
    settings.date_range = options.date_range;
    if (!settings.two_shades &&
        (settings.shallow_contour > settings.safety_contour || settings.safety_contour > settings.deep_contour)) {
        throw std::invalid_argument("Four depth shades require shallow contour <= safety contour <= deep contour");
    }
    return settings;
}

std::string updateExtension(unsigned number) {
    auto text = std::to_string(number);
    return "." + std::string(3 - text.size(), '0') + text;
}

std::size_t driverPreparationBytes(const fs::path& base, const std::vector<unsigned>& updates,
                                  std::stop_token stop) {
    constexpr std::uint64_t maximumSourceBytes = 512ULL << 20;
    std::uint64_t bytes = 0;
    const auto account = [&](const fs::path& path) {
        VSIStatBufL info{};
        if (VSIStatL(chart::platform::narrow(path).c_str(), &info) == 0 && info.st_size > 0) {
            bytes += std::min(maximumSourceBytes - bytes, static_cast<std::uint64_t>(info.st_size));
        }
    };
    account(base);
    for (const auto update : updates) {
        checkStop(stop);
        auto path = base;
        account(path.replace_extension(updateExtension(update)));
    }
    return wholeCellDecoderOverhead + static_cast<std::size_t>(bytes * 6);
}

struct VectorPortrayal {
    std::shared_ptr<const SymbolAtlas> atlas;
    std::optional<CatalogueCompiler> catalogue;
};

class ChartCompiler {
    struct VectorResources {
        std::size_t scratchLimit{};
        // Offline bulk preparation builds every mesh once for the current
        // profile. Reusable area triangulations only pay off when a later
        // profile or catalogue change recompiles the same generation.
        bool bulkPreparation{};
        fs::path featureDatabase;
#ifdef BBN_HAS_FEATURE_DATABASE
        std::optional<FeatureStore> featureStore;
        std::optional<FeatureStore> featureReader;
#endif
    };

public:
    ChartCompiler(WorkerPool& workers, const ChartSources& sources, std::stop_token stop,
                  std::shared_ptr<const VectorPortrayal> portrayal)
        : workers_(workers), portrayal_(sources.portrayal), cacheDirectory_(fs::weakly_canonical(fs::absolute(sources.cacheDirectory))),
          resources_(sources.resources), inventory_(cacheDirectory_ / "chart-inventory.sqlite"),
          rasterCache_(cacheDirectory_, resources_.get(), &workers), vectorPortrayal_(std::move(portrayal)) {
        checkStop(stop);
    }

    bool vectorReady() const { return static_cast<bool>(vector_); }
    const std::shared_ptr<const VectorPortrayal>& vectorPortrayal() const { return vectorPortrayal_; }

    void prepareVector(const ChartSources& sources, std::stop_token stop, bool parallelIndexReads,
                       ChartLoader::Purpose purpose) {
        checkStop(stop);
        auto vector = std::make_unique<VectorResources>();
        vector->bulkPreparation = purpose == ChartLoader::Purpose::preparation;
#ifdef BBN_HAS_FEATURE_DATABASE
        vector->featureDatabase = sources.featureDatabase.empty() ? cacheDirectory_ / "features.sqlite" :
            fs::absolute(sources.featureDatabase).lexically_normal();
        FeatureStore::Options writer{.resources = resources_, .inventory = cacheDirectory_ / "chart-inventory.sqlite",
                                     .parallelEncoding = workers_.size() > 1, .profile = sources.profilePreparation,
                                     .writerLimit = sources.featureWriters};
        std::vector<FeatureRegion> regions;
        if (sources.featureDatabase.empty() && nativeFeatureShards > 1) {
            const auto include = [&](const std::string& key, Bounds b, std::uint64_t bytes) {
                if (!b.valid()) return;
                const auto x = (b.west + b.east) * .5, y = (b.south + b.north) * .5;
                if (std::abs(x) <= 180 && std::abs(y) <= 90)
                    regions.push_back({key, x, y, std::max<std::uint64_t>(1, bytes)});
            };
            if (sources.providerCatalogue) {
                for (const auto& [id, cell] : *sources.providerCatalogue) {
                    if (cell.osea) {
                        // Shared detail packs have separate logical band 4 and 5 views.
                        include(cell.cell, cell.osea->display, cell.osea->length + 128 * cell.osea->featureCount);
                    } else if (!cell.coverage.empty() && cell.provider != ChartProvider::brasil &&
                               cell.provider != ChartProvider::peru) {
                        include(cell.cell, cell.coverage.front(), cell.downloadBytes());
                    }
                }
            }
            if (sources.enableNoaa) {
                try {
                    for (const auto& revision : cachedNoaaChartFootprints(cacheDirectory_, stop)) {
                        const auto& cell = revision.cell;
                        if (cell.coverage.empty()) continue;
                        std::error_code error;
                        const auto bytes = fs::file_size(cell.source, error);
                        include(cell.cell, cell.coverage.front(), error ? 1 : bytes);
                    }
                } catch (const std::exception& error) {
                    checkStop(stop);
                    std::clog << "NOAA shard planning: " << error.what() << '\n';
                }
            }
            writer.shards = nativeFeatureShards;
            writer.regions = regions;
        }
        // Keep more R-tree and FTS pages resident while loading a regional collection.
        // The manager charges the entire cache up front. Leave small budgets alone.
        if (parallelIndexReads && resources_) {
            const auto budget = resources_->snapshot().budget;
            const bool bulk = purpose == ChartLoader::Purpose::preparation;
            // Idle builds use the smaller in-memory portrayal buffer. Their
            // reservations still compete at optional priority and can spill.
            if (budget.temporaryBytes >= (128ULL << 20)) vector->scratchLimit = (bulk ? 28ULL : 12ULL) << 20;
            if (bulk && budget.cpuBytes > budget.temporaryBytes &&
                budget.cpuBytes - budget.temporaryBytes >= (256ULL << 20)) {
                writer.pageCacheKiB = 32 * 1024;
            }
        }
        try {
            vector->featureStore.emplace(vector->featureDatabase, FeatureStore::Mode::readWrite, writer);
        } catch (const ResourcePressure&) {
            if (writer.pageCacheKiB == FeatureStore::Options{}.pageCacheKiB) throw;
            writer.pageCacheKiB = FeatureStore::Options{}.pageCacheKiB;
            vector->featureStore.emplace(vector->featureDatabase, FeatureStore::Mode::readWrite, writer);
        }
        vector->featureDatabase = fs::canonical(vector->featureDatabase);
#else
        static_cast<void>(parallelIndexReads);
        if (!sources.featureDatabase.empty()) {
            throw std::runtime_error("This build has no SQLite chart feature database support");
        }
#endif
        if (!vectorPortrayal_) prepareVectorPortrayal(sources, stop, purpose);
#ifdef BBN_HAS_FEATURE_DATABASE
        if (parallelIndexReads) {
            // SQLite WAL lets bulk jobs look up exact versions while another cell is being indexed.
            try {
                vector->featureReader.emplace(vector->featureDatabase, FeatureStore::Mode::readOnly,
                    FeatureStore::Options{.pageCacheKiB = 512, .resources = resources_});
            } catch (const ResourcePressure&) {
                // The existing connection can serve reads when there is no room for another page cache.
            }
        }
#endif
        checkStop(stop);
        vector_ = std::move(vector);
    }

private:
    void prepareVectorPortrayal(const ChartSources& sources, std::stop_token stop, ChartLoader::Purpose purpose) {
        auto portrayal = std::make_shared<VectorPortrayal>();
        try {
            portrayal->catalogue.emplace(sources.cacheDirectory, sources.catalogue, sources.offline,
                                         sources.portrayal.palette, stop, purpose == ChartLoader::Purpose::display);
        } catch (const std::exception& error) {
            if (stop.stop_requested() || !sources.allowBasicPortrayal || !sources.catalogue.empty()) {
                throw;
            }
            std::cerr << "IHO portrayal unavailable: " << error.what()
                      << "\nUsing basic native portrayal\n";
        }
        if (portrayal->catalogue) {
            portrayal->atlas = portrayal->catalogue->atlas();
            if (resources_) {
                auto charge = resources_->tryReserve(ResourceKind::atlas,
                    portrayal->atlas->rgba.capacity() + portrayal->atlas->palette.capacity() * sizeof(std::uint32_t));
                if (!charge) throw ChartMemoryLimit("symbol atlas");
                struct ManagedAtlas {
                    ResourceReservation charge;
                    std::shared_ptr<const SymbolAtlas> atlas;
                };
                auto managed = std::make_shared<ManagedAtlas>(ManagedAtlas{std::move(*charge), portrayal->atlas});
                portrayal->atlas = std::shared_ptr<const SymbolAtlas>(std::move(managed), portrayal->atlas.get());
            }
        }
        checkStop(stop);
        vectorPortrayal_ = std::move(portrayal);
    }

public:
    // The compiler is reused between batches. Keep the shared atlas and
    // feature index, and select the cache for this safety profile.
    void updateSafety(const ChartSources& sources, std::stop_token stop, bool needsVector) {
        if (needsVector && (configuration_.empty() || portrayal_ != sources.portrayal)) {
            configuration_ = meshConfiguration(sources.portrayal, stop);
            portrayal_ = sources.portrayal;
        }
        portrayalRevision_ = sources.portrayalRevision;
    }

    std::uint64_t portrayalRevision() const { return portrayalRevision_; }
    std::string configurationFor(const fs::path& base, std::stop_token stop) const {
        if (!portrayal_.safety_depth && !portrayal_.safety_contour && !portrayal_.two_shades) return configuration_;
        const auto equivalent = implicitSafetyDefaults(settingsFor({}, base));
        return equivalent == portrayal_ ? configuration_ : meshConfiguration(equivalent, stop);
    }

    const fs::path& cacheDirectory() const { return cacheDirectory_; }
    const fs::path& featureDatabase() const { return vector_->featureDatabase; }
    const ResourceManager* resources() const { return resources_.get(); }

    ResourceReservation bulkScratch(std::size_t bytes) const {
        if (bytes <= vector_->scratchLimit) {
            if (auto charge = resources_->tryReserve(ResourceKind::preparation, bytes)) return std::move(*charge);
        }
        return {};
    }
    WorkerPool& workers() const { return workers_; }
    InventoryStore& inventory() const { return inventory_; }
    RasterTileCache& rasterCache() const { return rasterCache_; }

    std::size_t decoderBudget(std::size_t estimate, bool s101) const {
        // The S-101 driver indexes the entire input. For S-57, the same
        // estimate only sizes independently decoded slices within the budget.
        if (s101) return estimate;
        if (!resources_) return std::min<std::size_t>(estimate, 32 * 1024 * 1024);
        const auto budget = resources_->snapshot().budget;
        auto temporary = budget.temporaryBytes;
        if (currentJobPriority() >= Priority::shownRelief) temporary -= temporary / 4;
        auto capacity = std::min(temporary, budget.cpuBytes);
        if (budget.sharedBytes) capacity = std::min(capacity, budget.sharedBytes);
        return std::min(estimate, capacity);
    }

    ResourceReservation reservePreparation(const fs::path& source, std::size_t bytes, std::stop_token stop) const {
        if (!resources_) return {};
        prep::Timer timer(prep::memory);
        auto work = resources_->reserve(ResourceKind::preparation, bytes, stop,
                                        currentJobPriority(), std::chrono::milliseconds(350));
        checkStop(stop);
        if (!work) throw ChartMemoryLimit(source.filename().string());
        return std::move(*work);
    }

    void retain(Chart& chart, const ChartMeshRequest& request) const {
        auto bytes = residentBytes(chart);
        if (bytes > request.residentLimit) throw ChartPageTooLarge("Chart exceeds the residency budget: " + chart.id());
        if (!resources_) return;
        if (chart.rasterPage) {
            for (const auto* tiles : {&chart.rasterPage->tiles, &chart.rasterPage->filteredTiles}) {
                for (const auto& tile : *tiles) {
                    if (tile->memory) {
                        bytes -= std::min(tile->memory->bytes(), sizeof(ChartRasterTile) + tile->raster.rgba.capacity());
                    }
                }
            }
        }
        if (chart.managedMemory) {
            const auto charged = chart.managedMemory->bytes();
            if (bytes > charged && !chart.managedMemory->tryGrow(bytes - charged)) throw ChartMemoryLimit(chart.id());
            return;
        }
        auto charge = resources_->tryReserve(ResourceKind::completedResult, bytes);
        if (!charge) throw ChartMemoryLimit(chart.id());
        chart.managedMemory = std::make_shared<ResourceReservation>(std::move(*charge));
    }

    std::optional<Chart> read(const fs::path& mesh, std::stop_token stop, const ChartMeshRequest& request,
                              ResourceReservation* preparation = nullptr) const {
        auto result = cachedChart(mesh, resources_.get(), stop, request, preparation);
        if (result) display(*result);
        return result;
    }

    // Attaches the symbol atlas to a compiled or cached chart. Its vertex colors
    // stay palette tokens, so the chart suits every palette.
    void display(Chart& chart) const {
        chart.atlas = vectorPortrayal_->atlas;
        if (!chart.tiles.empty() && chart.atlas && chart.atlas->rgba.empty()) {
            throw std::logic_error("A preparation loader cannot serve display geometry");
        }
    }

    Chart compileToCache(const fs::path& path, const ChartRecordSource& dataset, const fs::path& workspace,
                         const fs::path& mesh, const fs::path& areaPath, bool indexedRecords, std::stop_token stop,
                         bool preview = false) const {
        checkStop(stop);
        prep::Timer timer(prep::mesh);
        const bool safetyProfile = indexedRecords && (portrayal_.safety_depth || portrayal_.safety_contour ||
            portrayal_.shallow_contour || portrayal_.deep_contour || portrayal_.two_shades);
        std::osyncstream(std::cerr) << (preview ? "Preparing OSEA viewport preview for " :
                                        safetyProfile ? "Preparing safety portrayal for " : "Preprocessing ")
                                    << path.filename().string() << '\n';
        const auto& catalogue = vectorPortrayal_->catalogue;
        if (!catalogue && dataset.metadata.standard == EncStandard::s101) {
            throw std::runtime_error("S-101 charts require the IHO portrayal catalogue");
        }
        const auto settings = settingsFor(portrayal_, path);
        const auto compile = [&](const fs::path& staging, AreaGeometryCache* geometry) {
            ChartCacheWriter writer(mesh, stop, resources_.get());
            const auto emit = [&](const Tile& tile) { writer.append(tile); };
            // Optional space for projected primitives and tiled copies. Under pressure
            // use the normal spill path without waiting for other compilers.
            ResourceReservation scratch;
            if (catalogue) {
                // S-57 also needs space for topology and the GDAL decoder.
                scratch = bulkScratch(path.extension() == ".osea" ? oseaPortrayalBytes : (24ULL << 20));
                if (!scratch.bytes()) scratch = bulkScratch(12ULL << 20);
            }
            auto result = catalogue
                ? catalogue->compileStreamed(path, settings, stop, portrayal_, dataset, staging, emit, geometry,
                                             scratch.bytes())
                : compileEnc(path, dataset, emit, staging, stop, settings);
            if (geometry) geometry->commit();
            writer.finish(result);
            return result;
        };
        if (!catalogue) return compile(workspace, nullptr);
        // Bulk preparation does not create the reusable area geometry. It held
        // 13% of a prepared Japan cache and needed several syncs per cell, but
        // only a later recompilation reads it. The viewer creates it then.
        if (vector_ && vector_->bulkPreparation) {
            std::error_code missing;
            if (!fs::exists(areaPath, missing)) return compile(workspace, nullptr);
        }
        const auto reportGeometryFailure = [&](const std::exception& failure) {
            checkStop(stop);
            std::osyncstream(std::cerr) << path.filename().string() << ": " << failure.what()
                                      << "; preparing without reusable area geometry\n";
        };
        std::optional<CacheLock> geometryLock;
        try {
            fs::create_directories(areaPath.parent_path());
            geometryLock.emplace(areaPath.string() + ".lock", stop, LOCK_EX | LOCK_NB);
        } catch (const std::system_error& failure) {
            reportGeometryFailure(failure);
            return compile(workspace, nullptr);
        }
        try {
            const TemporaryDirectory attempt(workspace);
            AreaGeometryCache geometry(areaPath, stop, resources_.get());
            auto result = compile(attempt.path(), &geometry);
            if (geometry.hits() || geometry.writes()) {
                std::osyncstream(std::clog) << result.name << ": area triangulations reused " << geometry.hits()
                    << ", generated " << geometry.writes() << '\n';
            }
            return result;
        } catch (const AreaGeometryCache::Error& failure) {
            reportGeometryFailure(failure);
            if (failure.corrupt) {
                std::error_code ignored;
                fs::remove(areaPath, ignored);
            }
        } catch (const ResourcePressure& failure) {
            reportGeometryFailure(failure);
        } catch (const std::system_error& failure) {
            reportGeometryFailure(failure);
        }
        geometryLock.reset();
        return compile(workspace, nullptr);
    }

#ifdef BBN_HAS_FEATURE_DATABASE
    bool beginInitialImport() const {
        vector_->featureReader.reset();
        return featureStore()->beginInitialImport();
    }
    // Queued cells may share a transaction, so exact lookups use the writer.
    void deferFeatureCommits(bool deferred) const {
        if (deferred) vector_->featureReader.reset();
        featureStore()->deferCommitSync(deferred);
    }
    FeatureStore* featureStore() const { return vector_->featureStore ? &*vector_->featureStore : nullptr; }
    const FeatureStore* featureReader() const {
        return vector_->featureReader ? &*vector_->featureReader : featureStore();
    }
#endif

private:
    NativePortrayalOptions implicitSafetyDefaults(const PortrayalSettings& defaults) const {
        auto equivalent = portrayal_;
        if (equivalent.safety_depth == defaults.safety_depth) equivalent.safety_depth.reset();
        if (equivalent.safety_contour == defaults.safety_contour) equivalent.safety_contour.reset();
        if (equivalent.two_shades == defaults.two_shades) equivalent.two_shades.reset();
        return equivalent;
    }

    std::string meshConfiguration(const NativePortrayalOptions& portrayal, std::stop_token stop) const {
        const auto& catalogue = vectorPortrayal_->catalogue;
        auto configuration = catalogue ? portrayalKey(portrayal, catalogue->layoutDigest(), stop) : "basic";
        if (!catalogue && portrayal != NativePortrayalOptions{}) {
            configuration += '-' + portrayalKey(portrayal, {}, stop);
        }
        return configuration;
    }

    WorkerPool& workers_;
    NativePortrayalOptions portrayal_;
    fs::path cacheDirectory_;
    std::shared_ptr<ResourceManager> resources_;
    mutable InventoryStore inventory_;
    mutable RasterTileCache rasterCache_;
    std::shared_ptr<const VectorPortrayal> vectorPortrayal_;
    std::unique_ptr<VectorResources> vector_;
    std::string configuration_;
    std::uint64_t portrayalRevision_{};
};

// Keep the generation and cell leases until the corresponding feature
// transaction is durable. Coverage may include multiple exclusions.
struct InitialCell {
    // Only new bundles are built outside the published namespace.
    fs::path stagingRoot;
    std::optional<CacheLock> lock;
    std::shared_ptr<DatasetGeneration> generation;
    CoveragePartSource coverage;
    InventoryRevision revision;
    std::vector<InventoryObservation> observations;
#ifdef BBN_HAS_FEATURE_DATABASE
    // Absent when the feature index already existed. Each cell then commits
    // separately, and the group sync makes those commits durable.
    const FeatureStore::GroupWriter* write{};
#endif
};

struct ChartIndex {
    const ChartCompiler& compiler;
    std::string source;
    std::string member;
    const std::string& fingerprint;
    InitialCell* initial{};

    [[nodiscard]] std::optional<std::string> meshVersion() const {
#ifdef BBN_HAS_FEATURE_DATABASE
        const auto order = compiler.featureReader()->managedRecordOrder({source, member, fingerprint});
        if (!order) return std::nullopt;
        return preparedMeshOrder(CHART_CACHE_VERSION, *order);
#else
        return preparedOrderPrefix(CHART_CACHE_VERSION) + "unindexed";
#endif
    }

    [[nodiscard]] bool write(const ChartRecordSource& dataset, std::stop_token stop,
                             const std::function<void()>& work = {}) const {
#ifdef BBN_HAS_FEATURE_DATABASE
        if (initial && initial->write) {
            (*initial->write)({source, member, fingerprint}, dataset, stop, work);
            return true;
        }
        return compiler.featureStore()->stage({source, member, fingerprint}, dataset, stop, work) ==
            FeatureStore::StageResult::written;
#else
        static_cast<void>(dataset);
        static_cast<void>(work);
        static_cast<void>(stop);
        return false;
#endif
    }

    std::optional<ChartRecordSource> read(std::stop_token stop) const {
#ifdef BBN_HAS_FEATURE_DATABASE
        // Nearby jobs must leave a quarter of the resident budget for the
        // viewport. Keep their reader small alongside the writer and inventory.
        const auto cacheKiB = currentJobPriority() == Priority::nearbyChart ? 256U : 512U;
        return compiler.featureReader()->records({source, member, fingerprint}, stop, cacheKiB);
#else
        static_cast<void>(stop);
        return std::nullopt;
#endif
    }
};

std::string inventoryKey(const fs::path& path, const std::string& member) {
    const auto source = path.generic_string();
    return std::to_string(source.size()) + ':' + source + member;
}

// Installed local charts are keyed by their source's cache record, as UTF-8
// text, so a chart kept inside the cache, such as an extracted archive,
// keeps its key in a copy of the cache on any system.
std::string recordInventoryKey(std::string_view record, std::string_view member) {
    return std::to_string(record.size()) + ':' + std::string(record) + std::string(member);
}

std::string localInventoryKey(const fs::path& cacheDirectory, const fs::path& origin, const std::string& member) {
    return recordInventoryKey(cacheRecordPath(cacheDirectory, origin), member);
}

InventoryRevision preparedRevision(ChartProvider provider, std::string identity, const fs::path& source,
                                   const std::string& member, const std::string& key,
                                   const ChartRecordSource& dataset, const Chart& chart,
                                   std::optional<std::size_t> archiveIndex, const CoveragePartConsumer& coverage) {
    InventoryRevision revision;
    auto& cell = revision.cell;
    const auto& metadata = dataset.metadata;
    revision.identity = std::move(identity);
    revision.status = InventoryStatus::prepared;
    revision.producer = metadata.producer;
    revision.standard = metadata.standard == EncStandard::s57 ? InventoryStandard::s57 : InventoryStandard::s101;
    revision.horizontalCrs = metadata.horizontalCrs;
    revision.soundingDatum = metadata.depthDatum;
    revision.elevationDatum = metadata.elevationDatum;
    revision.soundingUnits = metadata.depthUnits;
    revision.elevationUnits = metadata.elevationUnits;
    const auto* issue = featureAttribute(metadata.sourceAttributes, "DSID_ISDT");
    if (issue) revision.issueDate = attributeText(*issue);
    if (const auto* update = featureAttribute(metadata.sourceAttributes, "DSID_UADT")) {
        revision.updateDate = attributeText(*update);
    }
    std::error_code error;
    const auto bytes = fs::file_size(source, error);
    if (!error) revision.sourceBytes = bytes;
    cell.provider = provider;
    cell.source = source;
    cell.member = member;
    cell.cell = metadata.cell.empty() ? chart.name : metadata.cell;
    cell.edition = metadata.edition;
    cell.update = metadata.update;
    cell.fingerprint = key;
    cell.compilationScale = metadata.compilationScale ? metadata.compilationScale : chart.compilationScale;
    cell.usageBand = metadata.usageBand ? metadata.usageBand : chart.usageBand;
    cell.archiveIndex = archiveIndex;
    // Collect the bounded source-quality summary during the coverage scan.
    // The original records stay in the normalized, disk-backed feature index.
    const ChartRecordSource coverageSource{metadata, [&](const ChartRecordConsumer& consume) {
        dataset.replayKind(RecordKind::feature, [&](const ChartFeature& feature, std::size_t) {
            constexpr std::size_t qualityLimit = 1024;
            if (revision.qualitySummary.size() < qualityLimit &&
                (feature.sourceType == "M_QUAL" || feature.type == "QualityOfBathymetricData")) {
                const auto* quality = featureAttribute(feature.sourceAttributes, "CATZOC");
                if (!quality) quality = featureAttribute(feature.attributes, "categoryOfZoneOfConfidenceInData");
                if (quality) {
                    const auto item = feature.sourceId + '=' + attributeText(*quality);
                    const auto separator = revision.qualitySummary.empty() ? 0U : 1U;
                    if (item.size() + separator <= qualityLimit - revision.qualitySummary.size()) {
                        if (separator) revision.qualitySummary += ';';
                        revision.qualitySummary += item;
                    }
                }
            }
            consume(feature);
        }, [](std::string_view source, std::string_view type) {
            return source == "M_COVR" || type == "DataCoverage" ||
                   source == "M_QUAL" || type == "QualityOfBathymetricData";
        });
    }};
    replayDatasetCoverage(coverageSource, [&](Bounds bounds, std::span<const std::uint8_t> wkb, bool exclusion) {
        coverage(bounds, wkb, exclusion);
        if (!exclusion) revision.quality = CoverageQuality::cellPolygon;
    });
    return revision;
}

struct GenerationManifest {
    fs::path source;
    fs::path mesh;
    std::string member;
};

fs::path safeArtifactPath(const fs::path& directory, const fs::path& relative) {
    if (relative.empty() || relative.is_absolute() ||
        std::ranges::find(relative, fs::path("..")) != relative.end()) {
        throw std::runtime_error("Invalid path in chart generation manifest");
    }
    return directory / relative;
}

GenerationManifest readGenerationManifest(const fs::path& cacheDirectory, const InventoryRevision& revision) {
    const auto path = safeArtifactPath(cacheDirectory, revision.generationManifest);
    std::ifstream input(path);
    std::string format, fingerprint, source, mesh, member;
    if (!(input >> format >> fingerprint >> std::quoted(source) >> std::quoted(mesh) >> std::quoted(member)) ||
        format != "BBN-GENERATION-1" || fingerprint != revision.cell.fingerprint) {
        throw std::runtime_error("Invalid chart generation manifest: " + path.string());
    }
    const auto bundle = cacheDirectory / generationDirectory / fingerprint;
    return {safeArtifactPath(bundle, source), safeArtifactPath(bundle, mesh), std::move(member)};
}

void writeGenerationManifest(const fs::path& path, const fs::path& bundle, bool deferred, const fs::path& source,
                             const fs::path& mesh, std::string_view member, const fs::path& cacheRoot) {
    std::ostringstream manifest;
    manifest << "BBN-GENERATION-1\n" << bundle.filename().string() << '\n'
             << std::quoted(source.lexically_relative(bundle).generic_string()) << '\n'
             << std::quoted(mesh.lexically_relative(bundle).generic_string()) << '\n'
             << std::quoted(std::string(member)) << '\n';
    const auto bytes = std::move(manifest).str();
    publishFile(path, {std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size())}, !deferred);
    if (deferred) return;
    // publishFile already flushed the manifest. The mesh shares its parent,
    // so syncing the mesh and its ancestry also commits the manifest rename.
    syncGenerationArtifact(mesh, cacheRoot);
}

void copyGenerationInput(const fs::path& source, const fs::path& target, std::stop_token stop) {
    std::ifstream input(source, std::ios::binary);
    std::ofstream output(target, std::ios::binary);
    std::array<char, 64 * 1024> buffer{};
    if (!input || !output) throw std::runtime_error("Cannot stage chart source " + source.string());
    while (input.read(buffer.data(), buffer.size()) || input.gcount()) {
        checkStop(stop);
        output.write(buffer.data(), input.gcount());
        if (!output) throw std::runtime_error("Cannot copy chart source " + source.string());
    }
    output.close();
    if (!input.eof() || input.bad() || !output) {
        throw std::runtime_error("Cannot finish staging chart source " + source.string());
    }
}

// Downloaded NOAA archives are replaced by rename and never rewritten in
// place. Share the verified inode instead of storing a second copy in each
// generation. Fall back to a copy across file systems or without links.
bool linkCachedArchive(const fs::path& file, const fs::path& output, const fs::path& cacheDirectory) {
    const auto relative = fs::absolute(file).lexically_normal().lexically_relative(
        fs::absolute(cacheDirectory).lexically_normal());
    if (relative.empty() || *relative.begin() == "..") return false;
    std::error_code error;
    if (fs::is_symlink(file, error) || error) return false;
    fs::create_hard_link(file, output, error);
    return !error;
}

// OSEA normalization changes affect stored feature records as well as meshes.
// Keep the upstream tile checksum independent of this local generation key.
constexpr std::string_view oseaNormalization = "osea-11-v5-shared";
static_assert(oseaNormalization.starts_with("osea-"));
constexpr auto oseaMeshFamily = oseaNormalization.substr(5);

bool currentOseaGeneration(const InventoryRevision& revision) {
    return revision.generationManifest.parent_path().filename() == oseaMeshFamily;
}

// Source fingerprints include the logical filename. Probe the other view
// names with a temporary link to the verified input, so concurrent cold
// prepares can share one immutable inode even before inventory activation.
bool linkOseaSource(const fs::path& verified, const fs::path& output,
                    const DatasetGeneration& generation, const fs::path& bundle, unsigned views, std::stop_token stop) {
    std::error_code error;
    for (unsigned band = 4; band <= osea::bands.size(); ++band) {
        auto name = verified.filename().string();
        if (!(views & osea::bandBit(band)) || name.size() < 3 || name[1] == static_cast<char>('0' + band)) continue;
        name[1] = static_cast<char>('0' + band);
        const auto alias = verified.parent_path() / name;
        fs::create_hard_link(verified, alias, error);
        if (error) break;
        const auto key = fingerprintSources({alias}, stop, oseaNormalization);
        const auto peer = fs::path(key) / "source" / name;
        fs::create_hard_link(bundle.parent_path() / peer, output, error);
        if (error && bundle != generation.bundle())
            fs::create_hard_link(generation.bundle().parent_path() / peer, output, error);
        if (error) continue;
        // A pruned or corrupt sibling must never invalidate fresh input.
        if (fingerprintSources({output}, stop, oseaNormalization) == generation.version().fingerprint)
            return true;
        fs::remove(output);
    }
    fs::create_hard_link(verified, output, error);
    return !error;
}

fs::path stageGenerationInputs(const ChartCompiler& compiler, const DatasetGeneration& generation,
                               const fs::path& bundle, ChartProvider provider,
                               const fs::path& input, std::span<const fs::path> files, std::string_view context,
                               std::stop_token stop, const ProviderCell* advertised, bool syncWithLedger) {
    prep::Timer timer(prep::stage);
    const auto directory = bundle / "source";
    const auto path = directory / input.filename();
    if (fs::is_regular_file(path)) return path;
    fs::create_directories(bundle);
    // Only held during staging. Unlike the cell leases, these locks are
    // never nested across a group. Bound provider staging to 256 inodes.
    // Local archive members lock separately but share the source directory.
    // Keep their common lock stable even across a rolling upgrade.
    const auto slotName = generation.version().fingerprint.substr(0, 2) + ".source.lock";
    const auto lockPath = provider == ChartProvider::local ? bundle / ".source.lock"
                                                           : compiler.cacheDirectory() / "source-locks" / slotName;
    const CacheLock lock(lockPath, stop);
    if (fs::is_regular_file(path)) return path;

    std::optional<CacheLock> shared;
    const auto slice = advertised ? advertised->osea.get() : nullptr;
    if (slice && (slice->viewMask & osea::detailViews) == osea::detailViews) {
        // Bound the number of persistent lock files across catalog refreshes.
        // Contention only spans source staging, never decoding or portrayal.
        const auto slot = advertised->version().substr(0, 2);
        shared.emplace(input.parent_path().parent_path() / (slot + ".views.lock"), stop);
    }
    const TemporaryDirectory temporary(bundle);
    std::vector<fs::path> staged;
    bool linked = false;
    for (const auto& file : files) {
        auto& output = staged.emplace_back(temporary.path() / file.filename());
        if (slice && linkOseaSource(file, output, generation, bundle, slice->viewMask, stop)) continue;
        if (provider == ChartProvider::noaa && files.size() == 1 &&
            linkCachedArchive(file, output, compiler.cacheDirectory())) {
            linked = true;
            continue;
        }
        copyGenerationInput(file, output, stop);
    }
    if (fingerprintSources(staged, stop, context) != generation.version().fingerprint ||
        !fs::is_regular_file(temporary.path() / input.filename())) {
        throw std::runtime_error("Chart source changed while copying " + input.string());
    }
    // The link changed the archive's ctime. The verified inode is never
    // rewritten in place, so keep its digest while the download still names
    // it. A warm pass then does not hash the unchanged archive again.
    std::error_code unlinked;
    if (linked && fs::equivalent(files.front(), staged.front(), unlinked) && !unlinked)
        rememberRenamedSource(files.front(), files.front(), generation.version().fingerprint, compiler.cacheDirectory());
    // Private bundles stay unreachable until the group barrier. For a
    // public bundle the source must be durable before this rename.
    if (bundle == generation.bundle()) syncGenerationArtifacts(staged, temporary.path());
    fs::rename(temporary.path(), directory);
    // The ledger or group barrier covers the remaining ancestors.
    if (!syncWithLedger) syncGenerationDirectory(bundle, compiler.cacheDirectory());
    return path;
}

std::optional<unsigned> updateNumber(std::string_view text) {
    if (text.empty()) return {};
    unsigned value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return {};
    return value;
}

std::vector<unsigned> updateFiles(const fs::path& base) {
    const std::unique_ptr<char*, decltype(&CSLDestroy)> names(VSIReadDir(chart::platform::narrow(base.parent_path()).c_str()), CSLDestroy);
    if (!names) throw std::runtime_error("Cannot list the ENC update sequence for " + base.string());
    std::vector<unsigned> updates;
    for (auto cursor = names.get(); *cursor; ++cursor) {
        const auto name = fs::path(*cursor);
        const auto extension = name.extension().string();
        if (name.stem() != base.stem() || extension.size() != 4) continue;
        if (const auto number = updateNumber(std::string_view(extension).substr(1)); number && *number) {
            updates.push_back(*number);
        }
    }
    std::ranges::sort(updates);
    for (std::size_t i = 1; i < updates.size(); ++i) {
        if (updates[i] != updates[i - 1] + 1) {
            throw std::runtime_error("Incomplete ENC update sequence for " + base.string());
        }
    }
    return updates;
}

ChartRecordSource readGenerationDataset(const fs::path& base, const std::vector<unsigned>& updates,
                                        const fs::path& workspace, std::stop_token stop, bool s101,
                                        std::size_t decoderBytes, bool wholeCellFits, std::size_t bufferBytes) {
    struct ReadErrors {
        bool incomplete{};
        bool missingAttributeField{};
        ReadErrors() {
            CPLPushErrorHandlerEx([](CPLErr severity, CPLErrorNum code, const char* text) {
                const auto message = std::string_view(text);
                auto& errors = *static_cast<ReadErrors*>(CPLGetErrorHandlerUserData());
                // GDAL 3.10's NATF reader attempts to set a field by acronym
                // even when the per-object dictionary has no such field.
                if (severity == CE_Failure && code == CPLE_AppDefined && message == "Invalid index : -1") {
                    errors.missingAttributeField = true;
                    return;
                }
                if (severity >= CE_Failure || (severity == CE_Warning &&
                    (message.find("update") != message.npos || message.find("Update") != message.npos ||
                     message.find("RVER") != message.npos || message.find("for delete") != message.npos ||
                     message.find("for modify") != message.npos))) {
                    errors.incomplete = true;
                }
                CPLDefaultErrorHandler(severity, code, text);
            }, this);
        }
        ~ReadErrors() { CPLPopErrorHandler(); }
    } errors;
    // Keep room for the on-disk ISO 8211 index cache and normalized record
    // staging alongside the active S-57 driver slice.
    if (!wholeCellFits && decoderBytes <= s57SpoolOverhead) {
        throw ResourcePressure("S-57 preparation workspace exceeds the memory budget");
    }
    // A fitting cell can go straight through GDAL into the normalized spool.
    // Large cells still use the bounded topology index and independent slices.
    auto dataset = wholeCellFits ? spoolChartDataset(base, workspace, stop, bufferBytes)
                                 : spoolS57ChartDataset(base, workspace, decoderBytes - s57SpoolOverhead, stop, bufferBytes);
    const auto reported = updateNumber(dataset.metadata.update);
    const bool inland24 = !s101 && inlandEncProfileVersion(dataset.metadata) == "2.4";
    if (errors.incomplete || (errors.missingAttributeField && !inland24) ||
        (!updates.empty() && (!reported || *reported != updates.back()))) {
        throw std::runtime_error("The ENC reader did not validate the complete update sequence for " + base.string());
    }
    if (errors.missingAttributeField) {
        std::osyncstream(std::clog) << base.filename().string()
            << ": GDAL dictionaries omitted national Inland ENC attributes; semantic coverage is limited\n";
    }
    return dataset;
}

// GDAL 3.10 searches from .001 even for reissued S-57 bases. Private
// numbered copies let it validate the original embedded edition and UPDN.
fs::path reissuedDriverPath(const fs::path& base, const std::vector<unsigned>& updates,
                           const fs::path& directory, std::stop_token stop) {
    using VsiFile = std::unique_ptr<VSILFILE, decltype(&VSIFCloseL)>;
    const auto target = directory / base.filename();
    const auto copy = [&](const fs::path& source, const fs::path& destination) {
        const VsiFile input(VSIFOpenL(chart::platform::narrow(source).c_str(), "rb"), VSIFCloseL);
        std::ofstream output(destination, std::ios::binary);
        if (!input || !output) throw std::runtime_error("Cannot open reissued ENC input " + source.string());
        std::array<char, 64 * 1024> buffer{};
        for (;;) {
            checkStop(stop);
            const auto count = VSIFReadL(buffer.data(), 1, buffer.size(), input.get());
            output.write(buffer.data(), static_cast<std::streamsize>(count));
            if (!output || (count < buffer.size() && !VSIFEofL(input.get()))) {
                throw std::runtime_error("Cannot stage reissued ENC input " + source.string());
            }
            if (count < buffer.size()) break;
        }
        output.close();
        if (!output) throw std::runtime_error("Cannot finish staging reissued ENC input " + source.string());
    };
    copy(base, target);
    for (std::size_t i = 0; i < updates.size(); ++i) {
        auto source = base;
        auto destination = target;
        copy(source.replace_extension(updateExtension(updates[i])),
             destination.replace_extension(updateExtension(static_cast<unsigned>(i + 1))));
    }
    return target;
}

bool olderEdition(const DatasetMetadata& incoming, const InventoryRevision& installed) {
    const auto oldEdition = updateNumber(installed.cell.edition);
    const auto newEdition = updateNumber(incoming.edition);
    if (!oldEdition || !newEdition) return false;
    if (*newEdition != *oldEdition) return *newEdition < *oldEdition;
    const auto oldUpdate = updateNumber(installed.cell.update);
    const auto newUpdate = updateNumber(incoming.update);
    return oldUpdate && newUpdate && *newUpdate < *oldUpdate;
}

// Each spool replay opens its own cursor. An idle worker can index the
// cell alongside portrayal. With a full pool, get() performs the deferred
// write here. Always join before the caller releases the spool or staging
// directory, including on cancellation or failed portrayal.
auto compileWhileIndexing(WorkerPool& workers, auto write, const auto& compile) {
    const auto index = std::async(std::launch::deferred, std::move(write)).share();
    workers.tryPost(currentJobPriority(), [index] { index.wait(); });
    std::exception_ptr failure;
    try {
        compile();
    } catch (...) {
        failure = std::current_exception();
    }
    return std::pair{index.get(), failure};
}

// A second replay needs a record buffer and SQLite's assembled row.
// Use only space already admitted for this tile's decoder.
std::size_t oseaWriterBytes(const ChartCompiler& compiler, std::size_t decoderBytes, std::size_t largestGeometry) {
    // The viewer keeps one worker available for visible charts. With only
    // two workers, nearby prefetch would hold an extra workspace for an
    // index job that can only run serially.
    const unsigned required = currentJobPriority() == Priority::nearbyChart ? 3 : 2;
    const auto writer = preparationWorkspaceBytes + 2 * largestGeometry;
    return compiler.workers().size() >= required && preparationWorkspaceBytes + writer <= decoderBytes ? writer : 0;
}

std::optional<Chart> prepareGeneration(const ChartCompiler& compiler, ChartProvider provider, std::string identity,
                                      const fs::path& origin, const fs::path& input, std::string member,
                                      std::optional<std::size_t> archiveIndex, std::string key,
                                      const std::optional<InventoryRevision>& installed, std::stop_token stop,
                                      const ChartMeshRequest& request, bool warmOnly = false, bool preserveActive = false,
                                      const ProviderCell* advertised = nullptr,
                                      const std::function<void(std::size_t)>& decoderFinished = {},
                                      InitialCell* initial = nullptr) {
    // NOAA's stable cell ID is its inventory identity, while ZIP member paths
    // stay private to the source manifest.
    const InventoryGenerationKey lifecycle{"installed", identity, key};
    const auto needsPublication = !installed || installed->cell.fingerprint != key ||
                                  installed->generationManifest.empty();
    if (request.preparedOnly && needsPublication) return {};
    const auto baseName = member.empty() ? input.filename() : fs::path(member).filename();
    const auto configuration = compiler.configurationFor(baseName, stop);
    const auto configName = CHART_CACHE_VERSION "/" + configuration;
    bool publishing = needsPublication && !preserveActive;
    // During a headless import this worker holds the cell lock through publication.
    // Commit its lifecycle with the head instead of syncing the WAL at every step.
    const bool batch = publishing && warmOnly && request.verifyFrames;
    std::vector<InventoryObservation> pending;
    const auto observe = [&](InventoryObservation state) {
        if (batch) pending.push_back(std::move(state));
        else observeLifecycle(compiler.inventory(), lifecycle, state);
    };
    bool ingesting = false;
    bool portraying = false;
    try {
        // OSEA is staged as a standalone file, but feature lookups must
        // distinguish different cells originating in the same pack.
        const auto featureMember = provider == ChartProvider::openseamap ? baseName.string() :
            provider == ChartProvider::noaa ? std::string{} : member;
        auto generation = std::make_shared<DatasetGeneration>(compiler.cacheDirectory(),
            DatasetVersionRef{portablePathText(origin), featureMember, key}, compiler.featureDatabase(), stop);
        if (publishing) observe({ActivationState::staged});
        auto files = encSourceFiles({input, archiveIndex, key});
        if (files.empty()) throw std::runtime_error("Missing chart inputs for " + origin.string());
        const auto context = provider == ChartProvider::openseamap ? oseaNormalization : std::string_view{};
        const bool syncWithLedger = needsPublication && !generation->featureDatabase().empty();
        if (initial && fs::exists(generation->bundle())) initial->stagingRoot.clear();
        const bool deferred = initial && !initial->stagingRoot.empty();
        const auto bundle = deferred ? initial->stagingRoot / key : generation->bundle();
        if (deferred && !fs::create_directory(bundle))
            throw std::runtime_error("Duplicate staged generation");
        const auto publishedPath = [&](const fs::path& artifact) {
            return (generation->bundle() / artifact.lexically_relative(bundle)).lexically_relative(compiler.cacheDirectory());
        };
        const auto source = stageGenerationInputs(compiler, *generation, bundle, provider, input, files, context, stop,
                                                  advertised, syncWithLedger);
        if (publishing) observe({SourceAvailability::local});
        const auto base = member.empty() ? source : fs::path("/vsizip/{" + source.string() + '}') / member;
        const auto selector = fingerprintSources({}, stop, context.empty() ? std::string_view(member) : context);
        // Polygon triangulation depends on normalized geometry and the cell
        // projection, independently of the active portrayal catalogue and safety profile.
        const auto areaGeometry = bundle / "geometry" / "enc-areas-1" / (selector + ".sqlite");
        // InventoryStore persists generic path spelling. Use the same key
        // for feature rows and mesh record orders, even when the native path
        // contains backslashes and an inventory round trip returns slashes.
        const ChartIndex index{compiler, generation->version().source, featureMember, key, initial};
#ifdef BBN_HAS_FEATURE_DATABASE
        const auto version = initial && initial->write ? std::nullopt : index.meshVersion();
#else
        const auto version = initial ? std::nullopt : index.meshVersion();
#endif
        const auto needsIndex = !version;
        if (request.preparedOnly && needsIndex) return {};
        // A crash can leave the old meshes in place after the index commits.
        // Only open variants in the directory for the committed record order.
        // A competing writer can win staging, so obtain its order after commit.
        fs::path mesh;
        std::optional<CacheLock> meshLock;
        // Bind the canonical portrayal and archive member to one SHA-256
        // filename, leaving room for the lock suffix in Windows profiles.
        const auto digest = fingerprintSources({}, stop, configuration + ":" + selector);
        const auto family = context.empty() ? std::string_view("m") : oseaMeshFamily;
        const auto selectMesh = [&](const std::optional<std::string>& committed) {
            if (!committed) throw std::runtime_error("Missing committed chart index for " + origin.string());
            mesh = bundle / preparedMeshDirectory / *committed / family / (digest + ".mesh");
            fs::create_directories(mesh.parent_path());
            // The private group has exclusive ownership until the rename.
            if (!deferred) meshLock.emplace(mesh.string() + ".lock", stop);
        };
        if (version) selectMesh(version);
        auto readRequest = request;
        if (warmOnly) {
            readRequest = {};
            readRequest.metadataOnly = true;
            readRequest.verifyFrames = request.verifyFrames;
        }
        if (needsIndex) {
            observe({IngestionState::queued});
            ingesting = true;
        }
        // Activation must verify every frame, even when the caller only
        // reads the directory or displays a viewport page.
        readRequest.verifyFrames |= needsPublication;
        auto cached = needsIndex ? std::optional<Chart>{} : compiler.read(mesh, stop, readRequest);
        if (request.preparedOnly && !cached) return {};
        if (warmOnly && !needsIndex && !needsPublication && cached) return std::nullopt;
        ResourceReservation work;
        bool overlapIndex = false;
        std::size_t workspaceBytes{};
        std::optional<TemporaryDirectory> workspace;
        ResourceReservation recordBuffer;
        std::optional<ChartRecordSource> dataset;
        bool indexedRecords = false;
        if (!cached || needsPublication) {
            // Mesh pick IDs refer to the record order of the exact managed generation.
            if (!needsIndex) dataset = index.read(stop);
            indexedRecords = dataset.has_value();
            const auto updates = updateFiles(base);
            const auto estimate = driverPreparationBytes(base, updates, stop);
            workspaceBytes = std::min(preparationWorkspaceBytes, estimate);
            const bool community = provider == ChartProvider::openseamap;
            const bool s101 = !dataset && !community && isS101Cell(base);
            const auto decoderBytes = dataset ? 0 : community ? oseaDecoderReservation(estimate)
                                                               : compiler.decoderBudget(estimate, s101);
            work = compiler.reservePreparation(base, std::max(workspaceBytes, decoderBytes), stop);
            if (ingesting) observe({IngestionState::running});
            workspace.emplace(bundle);
            if (!dataset && community) {
                recordBuffer = compiler.bulkScratch(recordBufferBytes);
                if (!recordBuffer.bytes()) recordBuffer = compiler.bulkScratch(4ULL << 20);
                prep::Timer decodeTimer(prep::decode);
                dataset = spoolOseaDataset(base, workspace->path(), stop, {}, nullptr, recordBuffer.bytes());
                // The queued writer owns a compact copy, so portrayal
                // never shares the spool cursor with a second worker.
                overlapIndex = needsIndex && !generation->featureDatabase().empty() && compiler.workers().size() > 1;
                work.shrink(workspaceBytes);
                if (decoderFinished) decoderFinished(workspaceBytes);
            }
            if (!dataset) {
                prep::Timer decodeTimer(prep::decode);
                bool wholeCellFits = s101;
                const auto wholeBudget = compiler.decoderBudget(smallS57DecoderLimit, false);
                if (!s101 && estimate <= wholeBudget && wholeBudget > s57SpoolOverhead) {
                    // The scan uses one raw record at a time. Keep room for its
                    // buffer to grow within the reservation we already hold.
                    const auto measured = wholeS57CellWorkingBytes(base, updates, wholeBudget - s57SpoolOverhead,
                                                                  workspaceBytes / 2, stop);
                    if (measured) {
                        const auto required = std::max(workspaceBytes, *measured + s57SpoolOverhead);
                        wholeCellFits = work.tryGrow(required - std::min(required, work.bytes()));
                        if (wholeCellFits) work.shrink(required);
                    }
                }
                recordBuffer = compiler.bulkScratch(recordBufferBytes);
                if (!recordBuffer.bytes()) recordBuffer = compiler.bulkScratch(4ULL << 20);
                try {
                    dataset = readGenerationDataset(base, updates, workspace->path(), stop, s101, decoderBytes,
                                                    wholeCellFits, recordBuffer.bytes());
                } catch (const ResourcePressure&) {
                    throw;
                } catch (const std::exception&) {
                    checkStop(stop);
                    if (updates.empty() || updates.front() == 1 || s101) throw;
                    const TemporaryDirectory driverStaging(workspace->path());
                    const auto driverPath = reissuedDriverPath(base, updates, driverStaging.path(), stop);
                    dataset = readGenerationDataset(driverPath, updates, workspace->path(), stop, false, decoderBytes,
                                                    wholeCellFits, recordBuffer.bytes());
                }
                work.shrink(workspaceBytes);
            }
            if (advertised) {
                const auto& metadata = dataset->metadata;
                if (metadata.cell != advertised->cell ||
                    (!advertised->edition.empty() && updateNumber(metadata.edition) != updateNumber(advertised->edition)) ||
                    (!advertised->update.empty() && updateNumber(metadata.update) != updateNumber(advertised->update)) ||
                    (chartProvider(provider).profile == ProductProfile::inlandEnc24 && inlandEncProfileVersion(metadata) != "2.4") ||
                    (provider == ChartProvider::usace && metadata.producer != "553")) {
                    throw std::runtime_error("ENC dataset does not match the advertised cell edition/update: " + identity);
                }
            }
            if (installed && installed->cell.fingerprint != key && olderEdition(dataset->metadata, *installed)) {
                observe({SourceFreshness::superseded});
                throw std::runtime_error("Superseded ENC edition or update for " + origin.string());
            }
        }
        if (syncWithLedger || (needsIndex && !generation->featureDatabase().empty())) {
            const auto database = generationLedgerEntry(compiler.cacheDirectory(), generation->featureDatabase());
            const auto ledger = generationLedger(bundle, database, stop);
            // Public bundles in a group share their ancestor barriers.
            const auto& ledgerRoot = initial ? ledger.parent_path() : compiler.cacheDirectory();
            if (!fs::is_regular_file(ledger)) {
                publishFile(ledger, {std::span(reinterpret_cast<const std::uint8_t*>(database.data()), database.size())}, !deferred);
                if (!deferred) syncGenerationDirectory(ledger.parent_path(), ledgerRoot);
            } else {
                // A retry may encounter an incomplete earlier sync.
                syncGenerationArtifact(ledger, ledgerRoot);
            }
            // SQLite commits the staged index with WAL and synchronous=FULL.
            // Opening and closing the database directly would release process locks.
            if (needsIndex && provider != ChartProvider::openseamap &&
                warmOnly && request.verifyFrames && compiler.workers().size() > 1) {
                overlapIndex = work.tryGrow(preparationWorkspaceBytes);
            }
            if (!overlapIndex) {
                const bool retained = needsIndex && !index.write(*dataset, stop);
                observe({IngestionState::indexed});
                ingesting = false;
                if (needsIndex) selectMesh(index.meshVersion());
                if (retained) {
                    // Another writer supplied the authoritative pick ordinals.
                    dataset = index.read(stop);
                    if (!dataset) throw std::runtime_error("Cannot replay the indexed ENC generation for " + origin.string());
                    indexedRecords = true;
                }
            }
        }
        if (!cached) {
            observe({PortrayalState::queued, configName});
            observe({PortrayalState::preparing, configName});
            portraying = true;
        }
        Chart result;
        if (overlapIndex) {
            const TemporaryDirectory staging(workspace->path());
            const auto provisional = staging.path() / "unpublished.mesh";
            const auto compile = [&] {
                result = compiler.compileToCache(base, *dataset, staging.path(), provisional, areaGeometry, indexedRecords, stop);
            };
            bool wrote;
            std::exception_ptr portrayalFailure;
            if (provider == ChartProvider::openseamap) {
                // Even a saturated pool can portray this chart while the
                // writer drains older cells. Only publish after both finish.
                bool compiled = false;
                const auto tryCompile = [&] {
                    try {
                        compile();
                        compiled = true;
                    } catch (...) {
                        portrayalFailure = std::current_exception();
                    }
                };
                wrote = index.write(*dataset, stop, tryCompile);
                // Large or memory-limited cells were streamed synchronously.
                if (wrote && !compiled && !portrayalFailure) tryCompile();
            } else {
                std::tie(wrote, portrayalFailure) = compileWhileIndexing(compiler.workers(),
                    [&] { return index.write(*dataset, stop); }, compile);
            }
            work.shrink(workspaceBytes);
            observe({IngestionState::indexed});
            ingesting = false;
            selectMesh(index.meshVersion());
            if (wrote) {
                if (portrayalFailure) std::rethrow_exception(portrayalFailure);
                fs::rename(provisional, mesh);
            } else {
                // A retained generation supplies the authoritative pick ordinals.
                dataset = index.read(stop);
                if (!dataset) throw std::runtime_error("Cannot replay the indexed ENC generation for " + origin.string());
                result = compiler.compileToCache(base, *dataset, workspace->path(), mesh, areaGeometry, true, stop);
            }
        } else {
            result = cached ? std::move(*cached)
                            : compiler.compileToCache(base, *dataset, workspace->path(), mesh, areaGeometry, indexedRecords, stop);
        }
        if (!cached && !publishing) syncGenerationArtifact(mesh, compiler.cacheDirectory());
        if (batch) {
            std::error_code error;
            const auto bytes = fs::file_size(mesh, error);
            observe({PortrayalState::prepared, configName, {}, publishedPath(mesh),
                     error ? 0 : bytes});
        } else {
            try {
                compiler.inventory().recordPreparedPortrayal(lifecycle, configName,
                                                             publishedPath(mesh));
            } catch (const std::exception& failure) {
                std::osyncstream(std::cerr) << lifecycle.identity << " lifecycle: " << failure.what() << '\n';
            }
        }
        portraying = false;
        const auto update = dataset ? updateNumber(dataset->metadata.update) : updateNumber(installed->cell.update);
        std::optional<InventoryRevision> revision;
        // Preserve order and exclusions until activation. Keep common small
        // coverage sets inline and spill the rest outside the decoder workspace.
        std::shared_ptr<portrayal_sqlite::Database> coverage;
        std::vector<CoveragePolygon> inlineParts;
        std::size_t remainingCoverage = 16 * 1024;
        if (publishing) {
            std::optional<portrayal_sqlite::Statement> part;
            revision.emplace(preparedRevision(provider, identity, input, featureMember, key, *dataset,
                result, archiveIndex, [&](Bounds bounds, std::span<const std::uint8_t> wkb, bool exclusion) {
                    if (!coverage && inlineParts.size() < 16 && wkb.size() <= remainingCoverage) {
                        remainingCoverage -= wkb.size();
                        inlineParts.push_back({bounds, {wkb.begin(), wkb.end()}, exclusion});
                        return;
                    }
                    if (!coverage) {
                        const auto& scratch = deferred ? initial->stagingRoot : bundle;
                        coverage = std::make_shared<portrayal_sqlite::Database>(scratch / "inventory-coverage", stop,
                            "CREATE TABLE part(west REAL,south REAL,east REAL,north REAL,wkb BLOB,excluded INTEGER); BEGIN;");
                        part.emplace(coverage->get(), "INSERT INTO part VALUES(?,?,?,?,?,?)");
                    }
                    const auto [west, south, east, north] = bounds;
                    part->run(west, south, east, north, wkb, exclusion);
                }));
            if (coverage) {
                part.reset();
                portrayal_sqlite::execute(coverage->get(), "COMMIT;");
                sqlite3_db_release_memory(coverage->get());
            }
            revision->cell.source = origin;
            if (advertised) {
                revision->producer = advertised->producer;
                revision->standard = chartProvider(provider).product;
                revision->providerFingerprint = advertised->version();
            }
        }
        dataset.reset();
        recordBuffer.reset();
        workspace.reset();
        const auto handoff = !cached && !warmOnly && !readRequest.metadataOnly && !readRequest.viewport;
        if (!handoff) work.reset();
        if (!cached && !warmOnly) {
            // The writer just generated the checksums for the complete mesh.
            readRequest.verifyFrames = request.verifyFrames;
            auto page = compiler.read(mesh, stop, readRequest, handoff ? &work : nullptr);
            if (!page) throw std::runtime_error("Cannot reopen the newly prepared ENC mesh");
            result = std::move(*page);
        }
        if (!warmOnly) {
            result.encSource = {source, archiveIndex, key, update};
            result.generation = generation;
            result.portrayalRevision = compiler.portrayalRevision();
            if (provider == ChartProvider::local) {
                // Direct file and archive loads use the same ID as viewport
                // discovery, which names the source wherever it is.
                result.inventoryId = "file:" + inventoryKey(origin, member);
            } else if (provider != ChartProvider::noaa) {
                result.inventoryId = identity;
                result.sourcePackageVersion = advertised ? advertised->version() :
                    installed ? installed->providerFingerprint : std::string{};
                result.usageBand = chartBandForScale(result.compilationScale);
            }
            compiler.display(result);
            compiler.retain(result, request);
        }
        checkStop(stop);
        if (revision) {
            if (fingerprintSources(encSourceFiles({input, archiveIndex, key}), stop, context, compiler.cacheDirectory()) != key) {
                throw std::runtime_error("ENC source changed during preprocessing: " + origin.string());
            }
            auto manifest = mesh;
            manifest.replace_extension(".manifest");
            // Grouped imports persist the bundle name after all jobs join.
            writeGenerationManifest(manifest, bundle, deferred, source, mesh, member,
                                    syncWithLedger ? bundle : compiler.cacheDirectory());
            revision->generationManifest = publishedPath(manifest);
            observe({ActivationState::validated, {}, {}, revision->generationManifest});
            CoveragePartSource replayCoverage = [polygons = std::move(inlineParts), coverage = std::move(coverage), stop]
                (const CoveragePartConsumer& consume) {
                for (const auto& part : polygons) consume(part.envelope, part.wkb, part.exclusion);
                if (!coverage) return;
                portrayal_sqlite::Statement parts(coverage->get(),
                    "SELECT west,south,east,north,wkb,excluded FROM part ORDER BY rowid");
                while (parts.next()) {
                    checkStop(stop);
                    consume({parts.real(0), parts.real(1), parts.real(2), parts.real(3)}, parts.blob(4),
                            parts.integer(5) != 0);
                }
            };
            if (initial) {
                initial->coverage = std::move(replayCoverage);
                initial->revision = std::move(*revision);
                initial->observations = std::move(pending);
                initial->generation = std::move(generation);
                return std::nullopt;
            }
            prep::Timer timer(prep::activate);
            if (!compiler.inventory().activateGeneration(*revision, installed ? installed->publication : 0, stop,
                                                         replayCoverage, pending)) {
                throw std::runtime_error("A newer chart generation superseded " + origin.string());
            }
            publishing = false;
        }
        if (warmOnly) return std::nullopt;
        return result;
    } catch (const std::exception& failure) {
        if (ingesting) observe({stop.stop_requested() ? IngestionState::cancelled : IngestionState::failed,
                                {}, failure.what()});
        if (portraying) observe({stop.stop_requested() ? PortrayalState::invalidated : PortrayalState::failed,
                                 configName, failure.what()});
        if (publishing) observe({ActivationState::failed, {}, failure.what()});
        for (const auto& state : pending) observeLifecycle(compiler.inventory(), lifecycle, state);
        throw;
    }
}

std::optional<Chart> loadPublished(const ChartCompiler& compiler, const InventoryRevision& revision,
                                   std::stop_token stop, const ChartMeshRequest& request, bool warmOnly = false) {
    if (isRasterProvider(revision.cell.provider)) {
        auto result = loadPublishedRaster(revision, compiler.cacheDirectory(), request, warmOnly,
                                          compiler.portrayalRevision(), compiler.resources(), stop,
                                          &compiler.rasterCache());
        if (result) compiler.retain(*result, request);
        return result;
    }
    // The active/rollback reference protects the manifest. Take a lease
    // before reading it so a concurrent refresh may retire this generation.
    if (revision.cell.provider == ChartProvider::openseamap && !currentOseaGeneration(revision)) {
        throw std::runtime_error("OpenSeaMap cache format mismatch for " + revision.cell.cell +
                                 ". Download and prepare the current tile pack.");
    }
    const DatasetGeneration pin(compiler.cacheDirectory(),
        {portablePathText(revision.cell.source), revision.cell.member, revision.cell.fingerprint},
        compiler.featureDatabase(), stop);
    const auto manifest = readGenerationManifest(compiler.cacheDirectory(), revision);
    return prepareGeneration(compiler, revision.cell.provider, revision.identity, revision.cell.source,
                             manifest.source, manifest.member, revision.cell.archiveIndex, revision.cell.fingerprint,
                             revision, stop, request, warmOnly, true);
}

std::optional<Chart> loadNoaa(const ChartSources& sources, const ChartCompiler& compiler, const std::string& cell,
                              std::stop_token stop, std::string& refreshFailure,
                              const StagedNoaaCell* staged = nullptr, bool warmOnly = false,
                              bool downloadedAlias = false, InitialCell* initial = nullptr) {
    const auto saved = compiler.cacheDirectory() / "noaa" / (cell + ".zip");
    std::optional<CacheLock> lock;
    const auto trace = [&](std::string_view stage) {
        if (sources.profilePreparation)
            std::osyncstream(std::cerr) << "NOAA preparation " << cell << " | " << stage << std::endl;
    };
    trace("waiting for source lock");
    if (initial) initial->lock.emplace(saved.string() + ".lock", stop, LOCK_EX | LOCK_NB);
    else if (!staged) lock.emplace(saved.string() + ".lock", stop);
    trace("source lock acquired");
    const auto installed = compiler.inventory().active("installed", cell, /*includeCoverage=*/false);
    if (initial && installed) throw std::runtime_error("NOAA cell already installed");
    const bool refresh = staged && fs::weakly_canonical(fs::absolute(staged->archive)) != saved;
    std::string key;
    if (!refresh && !downloadedAlias && installed && !installed->generationManifest.empty()) {
        // A download-only refresh can advance the raw archive independently
        // of the installed mesh. Check it during an explicit cache sweep.
        if (warmOnly && sources.meshRequest.verifyFrames && fs::is_regular_file(saved)) {
            key = fingerprintSources({saved}, stop, {}, compiler.cacheDirectory());
        }
        if (key.empty() || key == installed->cell.fingerprint) {
            return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
        }
    }
    const auto input = refresh ? staged->archive : saved;
    if (!fs::is_regular_file(input)) {
        observeLifecycle(compiler.inventory(), {"installed", cell, {}}, {SourceAvailability::missing});
        throw std::runtime_error("No cached NOAA cell to prepare for " + cell);
    }
    if (key.empty()) key = fingerprintSources({input}, stop, {}, compiler.cacheDirectory());
    std::vector<fs::path> paths;
    try {
        paths = listEncArchiveCells(input, stop);
        if (std::ranges::none_of(paths, [&](const fs::path& path) { return path.stem() == cell; })) {
            throw std::runtime_error("NOAA archive did not contain " + cell + ".000");
        }
    } catch (const std::exception& error) {
        if (!stop.stop_requested()) observeLifecycle(compiler.inventory(), {"installed", cell, key},
                                                     {SourceAvailability::corrupt, {}, error.what()});
        throw;
    }
    const auto base = std::ranges::find_if(paths, [&](const fs::path& path) { return path.stem() == cell; });
    const auto archive = fs::path("/vsizip/{" + fs::absolute(input).lexically_normal().string() + '}');
    const auto member = base->lexically_relative(archive).generic_string();
    trace("archive and fingerprint verified");
    auto result = prepareGeneration(compiler, ChartProvider::noaa, cell, saved, input, member, {}, key,
                                    installed, stop, sources.meshRequest, warmOnly, false, nullptr, {}, initial);
    trace("generation ready");
    if (refresh) {
        // The reusable download and its HTTP validators are a convenience
        // after commit. Offline reopening uses the durable manifest even if
        // the process stops during this housekeeping step.
        try {
            commitChartDownload(staged->archive, saved);
            rememberRenamedSource(staged->archive, saved, key, sources.cacheDirectory);
            observeLifecycle(compiler.inventory(), {"installed", cell, {}}, {SourceFreshness::current});
            observeLifecycle(compiler.inventory(), {"installed", cell, key}, {SourceFreshness::current});
        } catch (const std::exception& error) {
            refreshFailure = "Chart activated, but the NOAA download alias could not be updated: " +
                std::string(error.what());
            std::osyncstream(std::cerr) << refreshFailure << '\n';
        }
    }
    return result;
}

// A cold urban cell may contain hundreds of thousands of records. Use the
// pack's spatial block directory to portray just the requested page while
// the loader prepares the complete cell. Never publish a subset as installed.
std::optional<Chart> previewOseaPage(const ChartSources& sources, const ChartCompiler& compiler,
                                    const ProviderCell& cell, const fs::path& tile, std::stop_token stop) {
    const auto& request = sources.meshRequest;
    if (!request.viewport || !cell.osea || cell.usage < 4 || cell.coverage.empty() ||
        (cell.osea->featureCount < 10'000 && cell.osea->length < 4 * 1024 * 1024)) return {};
    const auto& region = request.viewport->preferred;
    const auto sw = toGeographic({region.west, region.south});
    const auto ne = toGeographic({region.east, region.north});
    if (sw.longitude >= ne.longitude || sw.latitude >= ne.latitude) return {};
    const auto& box = cell.coverage.front();
    const auto width = std::max(0.0, std::min(ne.longitude, box.east) - std::max(sw.longitude, box.west));
    const auto height = std::max(0.0, std::min(ne.latitude, box.north) - std::max(sw.latitude, box.south));
    // Avoid paying for two nearly identical compilations on a wide view.
    if (width * height * 2 >= (box.east - box.west) * (box.north - box.south)) return {};

    // Keep a little detail in hand for zooming. The complete generation
    // always retains all SCAMIN ranges, including those beyond this page.
    const auto denominator = displayedScale({region.center(), request.viewport->metresPerPixel});
    const auto scale = static_cast<unsigned>(std::clamp(denominator * 0.85, 1.0, 200'000.0));
    const auto queryScale = cell.usage == osea::bandForScale(scale) ? scale : 0u;

    // Pick ordinals belong to the exact input stream used to build a mesh.
    // Keep the private index alive for outstanding picks, including after
    // the full mesh replaces this page. The spool and mesh can go immediately.
    struct Page {
        TemporaryDirectory directory;
        DatasetGeneration generation;
        Page(const fs::path& root, DatasetVersionRef version, std::stop_token stop)
            : directory(root), generation(directory.path(), std::move(version),
                  directory.path() / "features.sqlite", stop) {}
    };
    const auto key = fingerprintSources({}, stop, tile.string());
    const auto pack = providerPackagePath(compiler.cacheDirectory(), cell);
    auto page = std::make_shared<Page>(pack.parent_path(), DatasetVersionRef{pack.generic_string(), tile.filename().string(), key}, stop);
    const auto workspace = tile.parent_path();
    const auto mesh = workspace / "page.mesh";
    const auto decoderBytes = oseaDecoderReservation(driverPreparationBytes(tile, {}, stop));
    auto work = compiler.reservePreparation(tile, decoderBytes, stop);
    std::optional<Chart> chart;
    try {
        std::size_t largestGeometry{};
        auto records = spoolOseaDataset(tile, workspace, stop,
            OseaWindow{{sw.longitude, sw.latitude, ne.longitude, ne.latitude}, queryScale}, &largestGeometry);
        const auto compile = [&] {
            compiler.compileToCache(tile, records, workspace, mesh, workspace / "areas.sqlite", false, stop, true);
        };
#ifdef BBN_HAS_FEATURE_DATABASE
        const auto writerBytes = oseaWriterBytes(compiler, decoderBytes, largestGeometry);
        work.shrink(preparationWorkspaceBytes + writerBytes);
        const auto write = [&] {
            FeatureStore index(page->generation.featureDatabase(), FeatureStore::Mode::readWrite,
                               {.pageCacheKiB = 256, .resources = sources.resources,
                                .inventory = compiler.cacheDirectory() / "chart-inventory.sqlite"});
            return index.stage(page->generation.version(), records, stop);
        };
        if (writerBytes) {
            const auto [status, failure] = compileWhileIndexing(compiler.workers(), write, compile);
            if (failure) std::rethrow_exception(failure);
        } else {
            write();
            compile();
        }
#else
        work.shrink(preparationWorkspaceBytes);
        compile();
#endif
    } catch (const NoDrawableGeometry&) {
        // A neighbour may contribute only the nominal range of a light.
        // An empty offscreen page is valid. Defer its full import so that
        // it cannot stall the first visible tile for tens of seconds.
        if (width > 0 && height > 0) throw;
        const auto lower = toProjected({box.west, box.south});
        const auto upper = toProjected({box.east, box.north});
        chart.emplace();
        chart->name = cell.cell;
        chart->bounds = {lower.x, lower.y, upper.x, upper.y};
        chart->compilationScale = cell.compilationScale;
        chart->meshPage = ChartMeshPage{region};
    }
    work.reset();
    if (!chart) {
        // The temporary spatial query contains exactly the preview area.
        auto preview = request;
        preview.vectorReadAhead = false;
        chart = compiler.read(mesh, stop, preview);
    }
    if (!chart) return {};
    if (!chart->meshPage) chart->meshPage = ChartMeshPage{region, true};
    chart->meshPage->previewScale = std::max(1u, queryScale);
    chart->inventoryId = cell.id();
    chart->sourcePackageVersion = cell.version();
    chart->portrayalRevision = compiler.portrayalRevision();
    chart->usageBand = cell.usage;
    chart->generation = std::shared_ptr<const DatasetGeneration>(page, &page->generation);
    compiler.retain(*chart, request);
    return chart;
}

std::optional<Chart> loadProviderCell(const ChartSources& sources, const ChartCompiler& compiler,
                                      const ProviderCell& cell, std::stop_token stop, bool warmOnly,
                                      std::string& refreshFailure, bool useCachedArchive = false,
                                      const std::function<void(std::size_t)>& decoderFinished = {},
                                      InitialCell* initial = nullptr) {
    const auto saved = providerPackagePath(compiler.cacheDirectory(), cell);
    fs::create_directories(saved.parent_path());
    if (cell.snapshotOnly() && sources.offline && !warmOnly && !fs::is_regular_file(saved)) {
        installBrazilRasterSnapshotSheet(compiler.cacheDirectory(), cell.cell, compiler.resources(), stop, true);
    }
    std::optional<CacheLock> cellLock;
    if (initial) initial->lock.emplace(providerCellLockPath(saved, cell), stop, LOCK_EX | LOCK_NB);
    else cellLock.emplace(providerCellLockPath(saved, cell), stop);
    const auto installed = compiler.inventory().active("installed", cell.id(), /*includeCoverage=*/false);
    if (initial && installed) throw std::runtime_error("OSEA cell already installed");
    if (!useCachedArchive && cell.installedOnly() && (!installed || installed->generationManifest.empty())) {
        throw std::runtime_error("No installed chart for " + cell.id());
    }
    std::error_code archiveError;
    const bool localGenerationOnly = (cell.snapshotOnly() || (!sources.refresh && !sources.refreshCachedCells)) &&
        !fs::is_regular_file(saved, archiveError);
    if (!useCachedArchive && installed && !installed->generationManifest.empty() &&
        (cell.installedOnly() || (sources.offline && !cell.osea) || !refreshFailure.empty() || localGenerationOnly)) {
        return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
    }
    std::optional<CacheLock> packageLock;
    try {
        packageLock.emplace(saved.string() + ".lock", stop, LOCK_SH);
        if (cell.provider == ChartProvider::openseamap) {
            const auto pass = sources.meshRequest.oseaPass;
            const bool current = installed && installed->providerFingerprint == cell.version() &&
                currentOseaGeneration(*installed);
            if (current) {
                try {
                    return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
                } catch (const ChartPageTooLarge&) {
                    // Even the required rectangle of a prepared mesh can be
                    // too large. A spatial query can skip finer SCAMIN blocks.
                    if (warmOnly || pass == OseaPass::display) throw;
                    checkStop(stop);
                } catch (const ResourcePressure&) {
                    // A preview can cover the wait for a decoder. During
                    // refinement keep it pending and let the loader evict
                    // and retry instead of declaring that preview complete.
                    if (warmOnly || pass != OseaPass::preview) throw;
                    checkStop(stop);
                }
            }
            // Only the selected tile enters a generation. Avoid hashing,
            // copying or decoding its neighbours on every warm page load.
            const TemporaryDirectory staging(saved.parent_path());
            const auto tile = staging.path() / (cell.cell + ".osea");
            {
                prep::Timer timer(prep::extract);
                extractOseaTile(saved, cell, tile, stop);
            }
            packageLock.reset();
            if (!warmOnly && (pass == OseaPass::preview || current)) {
                try {
                    if (auto page = previewOseaPage(sources, compiler, cell, tile, stop)) return page;
                } catch (const ResourcePressure&) {
                    throw;
                } catch (const std::exception& failure) {
                    checkStop(stop);
                    std::osyncstream(std::clog) << cell.id() << ": preparing complete cell after page failure: "
                                                << failure.what() << '\n';
                }
            }
            const auto key = fingerprintSources({tile}, stop, oseaNormalization);
            if (pass == OseaPass::refine && !current) {
                // Publish the entire cell independently of whether every
                // visible mesh frame fits in the decoded chart budget.
                prepareGeneration(compiler, cell.provider, cell.id(), saved, tile, {}, {}, key,
                                  installed, stop, sources.meshRequest, true, false, &cell, decoderFinished);
                const auto ready = compiler.inventory().active("installed", cell.id(), /*includeCoverage=*/false);
                if (!ready) throw std::runtime_error("Missing prepared OpenSeaMap cell " + cell.cell);
                try {
                    return loadPublished(compiler, *ready, stop, sources.meshRequest);
                } catch (const ChartPageTooLarge&) {
                    checkStop(stop);
                    if (auto page = previewOseaPage(sources, compiler, cell, tile, stop)) return page;
                    throw;
                }
            }
            return prepareGeneration(compiler, cell.provider, cell.id(), saved, tile, {}, {}, key,
                                     installed, stop, sources.meshRequest, warmOnly, false, &cell, decoderFinished, initial);
        }
        const auto key = fingerprintSources({saved}, stop, {}, compiler.cacheDirectory());
        auto available = cell;
        available.packageVersion = cachedPackageVersion(saved);
        const bool currentPackage = !available.packageVersion.empty() && available.packageVersion == cell.packageVersion;
        if (isRasterProvider(cell.provider)) {
            auto result = loadRasterGeneration(available, saved, key, compiler.cacheDirectory(), compiler.inventory(),
                                               installed, sources.meshRequest, warmOnly, compiler.portrayalRevision(),
                                               compiler.resources(), stop, &compiler.rasterCache());
            if (result) {
                compiler.retain(*result, sources.meshRequest);
                const InventoryGenerationKey generation{"installed", cell.id(), result->generation->version().fingerprint};
                if (!sources.offline && refreshFailure.empty() && currentPackage &&
                    result->sourcePackageVersion == available.packageVersion) {
                    const auto fresh = cell.provider == ChartProvider::peru
                        ? InventoryObservation{SourceFreshness::publisherCurrencyUnknown, {},
                                               "The publisher catalogue does not report chart currency"}
                        : InventoryObservation{SourceFreshness::current};
                    observeLifecycle(compiler.inventory(), {"installed", cell.id(), {}}, fresh);
                    observeLifecycle(compiler.inventory(), generation, fresh);
                }
                if (result->rasterPage && result->rasterPage->hasPixels()) {
                    observeLifecycle(compiler.inventory(), generation, {PortrayalState::prepared, "bsb"});
                }
            }
            return result;
        }
        // The catalogue's edition and update describe the advertised archive.
        // A viewport may render an older cached package while refresh is deferred.
        if (!currentPackage) {
            available.edition.clear();
            available.update.clear();
        }
        const auto observeCurrent = [&] {
            if (currentPackage) observeLifecycle(compiler.inventory(), {"installed", cell.id(), key},
                                                {SourceFreshness::current});
        };
        if (installed && !installed->generationManifest.empty() && installed->cell.fingerprint == key &&
            (available.edition.empty() || updateNumber(installed->cell.edition) == updateNumber(available.edition)) &&
            (available.update.empty() || updateNumber(installed->cell.update) == updateNumber(available.update))) {
            auto result = loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
            if (result) result->sourcePackageVersion = available.packageVersion;
            observeCurrent();
            return result;
        }
        const auto bases = listEncArchiveCells(saved, stop, maxChartArchiveExpandedBytes, sources.resources.get());
        const auto base = std::ranges::find_if(bases, [&](const auto& path) { return path.stem() == cell.cell; });
        if (base == bases.end()) throw std::runtime_error("Package does not contain cell " + cell.id());
        if (std::ranges::count_if(bases, [&](const auto& path) { return path.stem() == cell.cell; }) != 1) {
            throw std::runtime_error("Ambiguous cell in package: " + cell.id());
        }
        const auto archive = fs::path("/vsizip/{" + saved.generic_string() + '}');
        const auto member = base->lexically_relative(archive).generic_string();
        const auto index = static_cast<std::size_t>(base - bases.begin());
        auto result = prepareGeneration(compiler, cell.provider, cell.id(), saved, saved, member, index, key,
                                        installed, stop, sources.meshRequest, warmOnly, false, &available);
        observeCurrent();
        if (!warmOnly) std::osyncstream(std::clog) << cell.id() << " | " << cell.producer.text()
            << " | edition " << (available.edition.empty() ? "see chart record" : available.edition)
            << " update " << (available.update.empty() ? "see chart record" : available.update) << '\n';
        return result;
    } catch (const ResourcePressure&) {
        throw;
    } catch (const std::exception& failure) {
        if (stop.stop_requested()) throw;
        refreshFailure = failure.what();
        if (packageLock && !sources.offline) noteRefresh(saved, refreshFailure);
        packageLock.reset();
        observeLifecycle(compiler.inventory(), {"installed", cell.id(), {}},
                         {SourceFreshness::failed, {}, refreshFailure});
        if (!installed || installed->generationManifest.empty()) throw;
        return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
    }
}

fs::path localLockDirectory(const ChartCompiler& compiler) {
    const auto lockDir = compiler.cacheDirectory() / generationDirectory / "local-locks";
    fs::create_directories(lockDir);
    return lockDir;
}

fs::path localArchiveLock(const fs::path& lockDir, const fs::path& origin, std::stop_token stop) {
    return lockDir / ("archive-" + fingerprintSources({}, stop, origin.generic_string()));
}

std::optional<Chart> loadLocalGeneration(const ChartCompiler& compiler, const fs::path& source,
                          const std::string& member, std::optional<std::size_t> archiveIndex,
                          std::string_view expectedFingerprint, std::stop_token stop, const ChartMeshRequest& request,
                          bool warmOnly = false) {
    const auto origin = fs::absolute(source).lexically_normal();
    const auto identity = localInventoryKey(compiler.cacheDirectory(), origin, member);
    const auto lockDir = localLockDirectory(compiler);
    std::optional<CacheLock> archiveLock;
    if (archiveIndex) archiveLock.emplace(localArchiveLock(lockDir, origin, stop), stop, LOCK_SH);
    const CacheLock lock(lockDir / fingerprintSources({}, stop, identity), stop);
    const auto installed = compiler.inventory().active("installed", identity, /*includeCoverage=*/false);
    try {
        const auto files = encSourceFiles({origin, archiveIndex});
        const auto key = fingerprintSources(files, stop, {}, compiler.cacheDirectory());
        if (!expectedFingerprint.empty() && key != expectedFingerprint) {
            throw std::runtime_error("ENC source changed after inventory discovery: " + origin.string());
        }
        return prepareGeneration(compiler, ChartProvider::local, identity, origin, origin, member,
                                 archiveIndex, key, installed, stop, request, warmOnly);
    } catch (const std::exception& error) {
        if (stop.stop_requested() || !installed || installed->generationManifest.empty()) throw;
        auto chart = loadPublished(compiler, *installed, stop, request, warmOnly);
        std::osyncstream(std::cerr) << "Still using the installed generation of " << origin
                                    << ": " << error.what() << '\n';
        return chart;
    }
}

Chart loadLocalCell(const fs::path& source, const ChartCompiler& compiler, std::stop_token stop,
                    const ChartMeshRequest& request) {
    return std::move(*loadLocalGeneration(compiler, source, {}, {}, {}, stop, request));
}

Chart loadInventoryCell(const ChartInventoryCell& cell, const ChartCompiler& compiler, std::stop_token stop,
                        const ChartMeshRequest& request) {
    return std::move(*loadLocalGeneration(compiler, cell.source, cell.member, cell.archiveIndex,
                                          cell.fingerprint, stop, request));
}

void streamLocalArchive(const fs::path& source, const ChartCompiler& compiler, WorkerPool& pool,
                        const std::function<void(Chart)>& onChart, std::stop_token stop, const ChartMeshRequest& request) {
    const auto origin = fs::absolute(source).lexically_normal();
    const auto key = fingerprintSources({origin}, stop, {}, compiler.cacheDirectory());
    const auto archive = fs::path("/vsizip/{" + origin.string() + '}');
    auto paths = listEncArchiveCells(origin, stop);
    for (auto& path : paths) path = path.lexically_relative(archive);
    bool complete = true;
    PreparationBatch batch(pool);
    batch.run(paths.size(), stop, [&](std::size_t index) {
        batch.post(index, Priority::visibleChart, [&, index] {
            return PreparationResult{.chart = loadLocalGeneration(compiler, origin, paths[index].generic_string(),
                                                                   index, key, stop, request)};
        });
        return true;
    }, [&](std::size_t, PreparationResult entry) {
        if (entry.error) std::rethrow_exception(entry.error);
        complete &= entry.chart && entry.chart->encSource.fingerprint == key;
        if (entry.chart) onChart(std::move(*entry.chart));
        return true;
    });
    if (!complete || stop.stop_requested()) return;
    std::unordered_set<std::string_view> members;
    members.reserve(paths.size());
#ifdef _WIN32
    std::vector<std::string> memberNames;
    memberNames.reserve(paths.size());
    for (const auto& path : paths) members.insert(memberNames.emplace_back(path.generic_string()));
#else
    for (const auto& path : paths) members.insert(path.native());
#endif
    const CacheLock archiveLock(localArchiveLock(localLockDirectory(compiler), origin, stop), stop);
    if (fingerprintSources({origin}, stop, {}, compiler.cacheDirectory()) != key ||
        !compiler.inventory().reconcileLocalArchive(origin, key, members, stop)) {
        throw std::runtime_error("ENC archive changed during preprocessing: " + origin.string());
    }
}

} // namespace

std::vector<fs::path> encSourceFiles(const EncSource& source) {
    if (source.path.empty()) return {};
    if (source.path.extension() == ".000") return localCellUpdates(source.path);
    return {source.path};
}

std::string encSourcesFingerprint(const std::vector<fs::path>& paths, std::stop_token stop,
                                  std::string_view context, const fs::path& cacheDirectory) {
    return fingerprintSources(paths, stop, context, cacheDirectory);
}

std::vector<ChartProvider> requestedProviderCatalogues(const ChartSources& sources) {
    std::vector<ChartProvider> providers;
    if (sources.area) {
        auto viewport = sources.areaView.value_or(ChartViewport{*sources.area, 6});
        viewport.area = *sources.area;
        providers = chartProvidersForView(sources.providers, viewport);
    }
    for (const auto& id : sources.remoteCells) {
        const auto prefix = id.find(':');
        if (prefix == id.npos) continue;
        const auto provider = chartProviderById(id.substr(0, prefix));
        if (provider && std::ranges::find(sources.providers, *provider) != sources.providers.end() &&
            std::ranges::find(providers, *provider) == providers.end()) {
            providers.push_back(*provider);
        }
    }
    return providers;
}

bool noaaCatalogueForView(const ChartSources& sources, std::span<const ChartProvider> regional) {
    if (!sources.enableNoaa) return false;
    // Inland US and marine NOAA coverage overlap. A USACE discovery hit
    // must not suppress a cold NOAA catalogue, including on initial load.
    if (!sources.offline && (!sources.automaticRegionalProviders || regional.empty() ||
        std::ranges::find(regional, ChartProvider::usace) != regional.end())) return true;
    std::error_code ignored;
    return fs::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored);
}

std::shared_ptr<const ProviderCatalogue> loadProviderCatalogues(const ChartSources& sources,
    std::span<const ChartProvider> providers, std::stop_token stop) {
    std::shared_ptr<ProviderCatalogue> result;
    ChartProviderSelection refreshed{0};
    for (const auto provider : providers) {
        if (stop.stop_requested()) return sources.providerCatalogue;
        const auto& descriptor = chartProvider(provider);
        try {
            auto catalogue = provider == ChartProvider::openseamap
                ? openOseaRegions(sources.cacheDirectory, sources.catalogueRefresh, sources.offline,
                                  stop, sources.resources.get(), sources.providerCatalogue.get())
                : openProviderCatalogue(provider, sources.cacheDirectory, sources.catalogueRefresh,
                                        sources.offline, stop, sources.resources.get());
            if (stop.stop_requested()) return sources.providerCatalogue;
            if (!result) {
                result = std::move(catalogue);
            } else {
                if (refreshed.contains(provider)) {
                    std::erase_if(*result, [&](const auto& row) { return row.second.provider == provider; });
                }
                result->merge(*catalogue);
            }
            refreshed.set(provider, true);
        } catch (const std::exception& failure) {
            if (stop.stop_requested()) return sources.providerCatalogue;
            std::osyncstream(std::cerr) << descriptor.title << ": " << failure.what() << '\n';
        }
        if (sources.refreshStatus) {
            if (provider == ChartProvider::openseamap) {
                for (auto region : oseaRegions)
                    sources.refreshStatus(std::string(oseaProvider(region).title),
                                          readRefreshStatus(oseaCataloguePath(sources.cacheDirectory, region)));
            } else {
                sources.refreshStatus(std::string(descriptor.title),
                                      readRefreshStatus(providerCataloguePath(sources.cacheDirectory, provider)));
            }
            if (provider == ChartProvider::peru) {
                sources.refreshStatus("Peru SEHINAV river raster", readRefreshStatus(
                    providerCataloguePath(sources.cacheDirectory, provider).parent_path() / sehinavCatalogueFile));
            }
        }
    }
    // Retain unaffected providers and the last good rows of failed refreshes.
    // The old snapshot may still be in use by workers from the previous view.
    if (stop.stop_requested()) return sources.providerCatalogue;
    if (!result) return sources.providerCatalogue ? sources.providerCatalogue : std::make_shared<ProviderCatalogue>();
    if (sources.providerCatalogue) {
        for (const auto& [id, cell] : *sources.providerCatalogue) {
            if (stop.stop_requested()) return sources.providerCatalogue;
            if (!refreshed.contains(cell.provider)) result->emplace(id, cell);
        }
    }
    return result;
}

fs::path remoteChartArchive(const ChartSources& sources, const std::string& id) {
    if (const auto* provider = remoteProviderCell(sources, id)) return provider->sourcePath(sources.cacheDirectory);
    return remoteArchive(sources, id);
}

void prefetchChartPackages(const ChartSources& sources, const std::vector<std::string>& cells,
                           std::stop_token stop, CellCancellation* cancellation) {
    if (sources.offline || !sources.prefetchNm || cells.empty() || stop.stop_requested()) return;
    RemoteDownloads downloads(sources, cells, cells.size(), nullptr, Priority::nearbyChart, stop, cancellation);
    std::exception_ptr failure;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        auto result = downloads.takeNext(stop);
        if (!result) return;
        // Allow the other transfer to finish even if one package failed.
        if (!failure) failure = result->second.error;
    }
    if (failure && !stop.stop_requested()) std::rethrow_exception(failure);
}

namespace {

std::size_t cacheChartPackages(const ChartSources& sources, const std::vector<std::string>& cells, bool verifyCached,
                               const std::function<void(LoadProgress)>& onProgress, std::stop_token stop) {
    std::size_t failures = 0;
    const auto progress = [&](std::size_t completed, std::size_t total, std::string label) {
        if (onProgress && !stop.stop_requested()) onProgress({completed, total, std::move(label)});
    };
    const auto snapshot = brazilRasterSnapshotPath(sources.cacheDirectory);
    const auto label = [&](const std::string& id) {
        if (verifyCached && isCommunityChart(id)) return remoteChartArchive(sources, id).filename().string();
        return remoteChartArchive(sources, id) == snapshot
            ? "brasil: OpenCPN RNC " + std::string(brazilRasterSnapshotDate) : id;
    };
    if (sources.offline) {
        for (std::size_t index = 0; index < cells.size() && !stop.stop_requested(); ++index) {
            const auto& cell = cells[index];
            const auto path = remoteChartArchive(sources, cell);
            const bool present = fs::is_regular_file(path);
            const auto* provider = remoteProviderCell(sources, cell);
            if (present) {
                try {
                    if (provider && provider->osea) validateOseaPack(path, *provider, stop);
                    else if (path == snapshot) verifyBrazilRasterSnapshot(path, stop);
                    else if (!provider && verifyCached) validateNoaaCellArchive(path, cell, stop);
                } catch (const std::exception& failure) {
                    if (stop.stop_requested()) return failures;
                    ++failures;
                    progress(index + 1, cells.size(), label(cell) + ": " + failure.what());
                    continue;
                }
            }
            failures += !present;
            progress(index + 1, cells.size(), label(cell) + (present ? ": cached" : ": archive not cached"));
        }
    } else if (!stop.stop_requested()) {
        RemoteDownloads downloads(sources, cells, cells.size(), nullptr, Priority::visibleChart, stop, nullptr, verifyCached);
        for (std::size_t completed = 0; completed < cells.size(); ++completed) {
            auto result = downloads.takeNext(stop);
            if (!result) return failures;
            auto& [index, download] = *result;
            const auto& cell = cells[index];
            try {
                if (download.error) std::rethrow_exception(download.error);
                if (!download.refreshFailure.empty()) throw std::runtime_error(download.refreshFailure);
                progress(completed + 1, cells.size(), label(cell) + (download.downloadedAlias ? ": downloaded" : ": cached"));
            } catch (const std::exception& failure) {
                ++failures;
                progress(completed + 1, cells.size(), label(cell) + ": " + failure.what());
            }
        }
    }
    return failures;
}

} // namespace

void downloadProviderCharts(const ChartSources& input, ChartProvider provider,
                            const std::function<void(LoadProgress)>& onProgress, std::stop_token stop, OseaRegion region) {
    if (stop.stop_requested()) return;
    auto sources = input;
    const auto& cache = sources.cacheDirectory;
    sources.refreshCachedCells = sources.refresh || sources.cellRefresh.manualSince != RefreshTime{} ||
                                 sources.cellRefresh.maxAge.count() > 0;
    std::vector<std::string> cells;
    fs::path catalogue;
    bool complete = true;
    if (provider == ChartProvider::noaa) {
        sources.providerCatalogue.reset();
        catalogue = cache / "noaa" / "catalog-v1.txt";
        cells = withNoaaCatalogueRefresh(cache, sources.catalogueRefresh, sources.offline, stop,
            [&](bool refresh) { return allNoaaCells(cache, refresh, sources.offline, stop); });
    } else if (provider == ChartProvider::openseamap) {
        catalogue = oseaCataloguePath(cache, region);
        sources.providerCatalogue = openOseaRegion(region, cache, sources.catalogueRefresh, sources.offline,
                                                   stop, sources.resources.get());
        // One archive may contain thousands of tiles across multiple bands.
        // Keep a single representative per digest, independent of map order.
        std::map<std::string_view, std::string_view> packs;
        for (const auto& [id, cell] : *sources.providerCatalogue) {
            if (stop.stop_requested()) return;
            complete &= cell.osea->pack->releaseComplete;
            const auto [it, inserted] = packs.try_emplace(cell.archiveId(), id);
            if (!inserted && id < it->second) it->second = id;
        }
        cells.reserve(packs.size());
        for (const auto& [digest, id] : packs) cells.emplace_back(id);
        std::ranges::sort(cells);
    } else {
        throw std::invalid_argument("Full downloads support NOAA ENC and regional OpenSeaMap charts");
    }
    if (stop.stop_requested()) return;
    if (cells.empty()) throw std::runtime_error("No active chart packages in " + catalogue.string());
    // A failed catalogue refresh can still supply useful cached coverage.
    // Finish all available packages but do not claim the update succeeded.
    const bool checkUpdates = !sources.offline && (sources.catalogueRefresh.manualSince != RefreshTime{} ||
                                                  sources.catalogueRefresh.maxAge.count() > 0);
    const auto failure = checkUpdates ? readRefreshStatus(catalogue).failure : std::string{};
    std::size_t failed = 0;
    if (provider == ChartProvider::noaa && !sources.offline) {
        cacheNoaaCollection(cache / "noaa", cells, sources.cellRefresh, sources.refresh,
            [&](std::size_t done, std::size_t total, std::string label) {
                if (onProgress) onProgress({done, total, std::move(label)});
            }, stop, sources.resources.get());
    } else {
        failed = cacheChartPackages(sources, cells, true, onProgress, stop);
    }
    if (stop.stop_requested()) return;
    if (failed) throw std::runtime_error(std::to_string(failed) + " of " + std::to_string(cells.size()) +
                                         " chart packages missing or invalid");
    if (!failure.empty()) throw std::runtime_error("Used the cached catalogue after refresh failed: " + failure);
    if (!complete) throw std::runtime_error("OSEA release is still in progress. Retry with --refresh.");
}

void downloadChartsForRadius(const ChartSources& input, Point longitudeLatitude, ChartArea bounds, double radiusNm,
                             const std::function<void(LoadProgress)>& onProgress, std::stop_token stop) {
    Bounds area{bounds.west, bounds.south, bounds.east, bounds.north};
    if (area.east < area.west) area.east += 360;
    if (!area.valid() || !std::isfinite(radiusNm) || radiusNm <= 0) {
        throw std::invalid_argument("Chart download requires a valid geographic radius");
    }
    auto sources = input;
    sources.refreshCachedCells = sources.refresh || sources.cellRefresh.manualSince != RefreshTime{} ||
                                 sources.cellRefresh.maxAge.count() > 0;
    std::vector<ChartProvider> providers;
    for (const auto provider : sources.providers) {
        const auto& descriptor = chartProvider(provider);
        if (!descriptor.hasCatalogue()) continue;
        if (!sources.automaticRegionalProviders || !descriptor.overlapsCoverageHint ||
            descriptor.overlapsCoverageHint(area)) {
            providers.push_back(provider);
        }
    }

    std::size_t failures = 0;
    const auto progress = [&](std::size_t completed, std::size_t total, std::string label) {
        if (onProgress && !stop.stop_requested()) onProgress({completed, total, std::move(label)});
    };
    if (!sources.providerCatalogue) {
        auto catalogues = std::make_shared<ProviderCatalogue>();
        for (const auto provider : providers) {
            if (stop.stop_requested()) return;
            const auto& descriptor = chartProvider(provider);
            if (provider == ChartProvider::openseamap) {
                for (auto region : oseaRegions) {
                    const auto market = oseaProvider(region);
                    if (!market.overlapsCoverageHint(area)) continue;
                    try {
                        auto rows = openOseaRegion(region, sources.cacheDirectory, sources.catalogueRefresh,
                                                   sources.offline, stop, sources.resources.get());
                        if (rows->empty()) throw std::runtime_error("regional catalogue unavailable");
                        catalogues->merge(*rows);
                    } catch (const std::exception& failure) {
                        if (stop.stop_requested()) return;
                        ++failures;
                        progress(0, 0, std::string(market.title) + ": " + failure.what());
                    }
                }
                continue;
            }
            try {
                if (sources.offline && provider != ChartProvider::peru && descriptor.readCatalogue &&
                    !fs::is_regular_file(providerCataloguePath(sources.cacheDirectory, provider))) {
                    if (sources.automaticRegionalProviders) continue;
                    throw std::runtime_error("catalogue is not cached");
                }
                const auto catalogue = openProviderDownloadCatalogue(provider, sources.cacheDirectory,
                    sources.catalogueRefresh, sources.offline, stop, sources.resources.get());
                catalogues->merge(*catalogue);
            } catch (const std::exception& failure) {
                ++failures;
                progress(0, 0, std::string(descriptor.title) + ": " + failure.what());
            }
        }
        sources.providerCatalogue = std::move(catalogues);
    }
    std::vector<ChartInventoryCell> regional;
    for (const auto& [id, cell] : *sources.providerCatalogue) {
        if (stop.stop_requested()) return;
        if (!cell.installedOnly() && std::ranges::find(providers, cell.provider) != providers.end()) {
            regional.push_back(cell.inventoryCell(sources.cacheDirectory));
        }
    }
    // A publisher catalogue can overlap regional coverage. The viewport's
    // regional display preference is not a download selection rule.
    const bool includeNoaa = sources.enableNoaa &&
        (!sources.offline || !sources.automaticRegionalProviders ||
         fs::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt"));
    if (sources.offline && !includeNoaa && regional.empty()) {
        throw std::runtime_error("Offline chart coverage checks require a cached chart catalogue");
    }
    const auto select = [&](bool noaa, bool refresh) {
        return chartCellsWithinRadius(longitudeLatitude, radiusNm, regional, sources.cacheDirectory,
                                     noaa, refresh, sources.offline, stop);
    };
    std::vector<std::string> cells;
    try {
        cells = includeNoaa ? withNoaaCatalogueRefresh(sources.cacheDirectory, sources.catalogueRefresh, sources.offline,
            stop, [&](bool refresh) { return select(true, refresh); }, [&](std::string failure) {
                progress(0, 0, "NOAA catalogue: " + failure);
            }) : select(false, false);
    } catch (const std::exception& failure) {
        if (stop.stop_requested()) return;
        if (!includeNoaa) throw;
        ++failures;
        progress(0, 0, "NOAA catalogue: " + std::string(failure.what()));
        cells = select(false, false);
    }
    std::set<fs::path> packages;
    std::erase_if(cells, [&](const auto& id) { return !packages.insert(remoteChartArchive(sources, id)).second; });
    if (cells.empty()) progress(0, 0, "No chart packages selected within the radius");
    else failures += cacheChartPackages(sources, cells, false, onProgress, stop);
    if (failures && !stop.stop_requested()) {
        throw std::runtime_error("Some chart catalogues or packages could not be cached");
    }
}

fs::path defaultCacheDirectory() {
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA"); local && *local)
        return fs::path(local) / "bbn-chartplotter" / "cache";
#endif
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && fs::path(xdg).is_absolute()) {
        return fs::path(xdg) / "chartplotter";
    }
    const char* home = std::getenv("HOME");
    if (home && *home) {
        return fs::path(home) / ".cache" / "chartplotter";
    }
    throw std::runtime_error("Set HOME or provide --cache-dir");
}

CellCancellation::CellCancellation(const std::vector<std::string>& cells,
                                   std::shared_ptr<const ProviderCatalogue> catalogue)
    : catalogue_(std::move(catalogue)) {
    for (std::size_t index = 0; index < cells.size(); ++index) {
        cells_.try_emplace(cells[index], Cell{index, {}});
        if (const auto id = package(cells[index])) packages_.try_emplace(*id);
    }
}

std::optional<CellCancellation::Package> CellCancellation::package(const std::string& cell) const {
    // NOAA has one archive per cell, outside the regional catalogue. Back
    // the key with our own copy even if the caller passed temporary IDs.
    if (cell.size() == 8 && cell.starts_with("US")) {
        const auto stored = cells_.find(cell);
        if (stored != cells_.end()) return Package{ChartProvider::noaa, stored->first};
    }
    if (!catalogue_) return std::nullopt;
    const auto found = catalogue_->find(cell);
    if (found == catalogue_->end()) return std::nullopt;
    // The individual sheets share a single transfer across pans and zooms.
    if (found->second.snapshotOnly()) return Package{found->second.provider, brazilRasterSnapshotUrl};
    return Package{found->second.provider, found->second.archiveId()};
}

void CellCancellation::keepOnly(const std::vector<std::string>& keep) {
    const std::unordered_set<std::string_view> wanted(keep.begin(), keep.end());
    std::set<Package> wantedPackages;
    if (!packages_.empty()) {
        for (const auto& cell : keep) {
            if (const auto id = package(cell)) wantedPackages.insert(*id);
        }
    }
    // request_stop runs callbacks synchronously. No cancellation lock may be
    // held here because a callback can inspect cell or transfer state.
    for (auto& [cell, task] : cells_) {
        if (!wanted.contains(cell)) task.stop.request_stop();
    }
    for (auto& [id, transfer] : packages_) {
        if (!wantedPackages.contains(id)) transfer.stop.request_stop();
    }
}

bool CellCancellation::keepPredictedTransfer(std::span<const std::string> missing) {
    if (missing.empty() || !packageTransferring(missing.front())) return false;
    const auto shared = package(missing.front());
    // Never delay another missing chart, especially one already on disk.
    if (!std::ranges::all_of(missing, [&](const auto& id) { return package(id) == shared; })) return false;
    for (auto& [id, task] : cells_) task.stop.request_stop();
    for (auto& [id, transfer] : packages_) {
        if (id != *shared) transfer.stop.request_stop();
    }
    return true;
}

bool CellCancellation::cancelled(const std::string& cell) const {
    return token(cell).stop_requested();
}

std::stop_token CellCancellation::token(const std::string& cell) const {
    const auto found = cells_.find(cell);
    return found == cells_.end() ? std::stop_token{} : found->second.stop.get_token();
}

std::stop_token CellCancellation::transferToken(const std::string& cell) const {
    if (const auto id = package(cell)) {
        const auto found = packages_.find(*id);
        if (found != packages_.end()) return found->second.stop.get_token();
    }
    return token(cell);
}

bool CellCancellation::packageTransferring(const std::string& cell) const {
    const auto id = package(cell);
    if (!id) return false;
    const std::lock_guard lock(transferMutex_);
    const auto found = packages_.find(*id);
    return found != packages_.end() && found->second.active && !found->second.stop.stop_requested();
}

void CellCancellation::setPackageTransferring(const std::string& cell, bool active) {
    const auto id = package(cell);
    if (!id) return;
    const std::lock_guard lock(transferMutex_);
    const auto found = packages_.find(*id);
    if (found == packages_.end()) return;
    if (active) ++found->second.active;
    else if (found->second.active) --found->second.active;
}

std::size_t CellCancellation::rank(const std::string& cell) const {
    const auto found = cells_.find(cell);
    return found == cells_.end() ? std::numeric_limits<std::size_t>::max() : found->second.rank;
}

void streamCharts(const ChartSources& sources, const std::function<void(Chart)>& onChart,
                  const std::function<void(LoadProgress)>& onProgress, std::stop_token stop,
                  WorkerPool* pool) {
    std::optional<WorkerPool> owned;
    if (!pool) pool = &owned.emplace(defaultWorkerCount(), sources.resources);
    ChartLoader loader(*pool, sources.meshRequest.metadataOnly ? ChartLoader::Purpose::preparation
                                                              : ChartLoader::Purpose::display);
    loader.stream(sources, [&](Chart chart) {
        if (chart.managedMemory) chart.managedMemory->reclassify(ResourceKind::decodedChart);
        onChart(std::move(chart));
    }, onProgress, stop);
}

struct ChartLoader::Impl {
    Impl(WorkerPool& workers, Purpose purpose) : pool(workers), purpose(purpose) {}

    WorkerPool& pool;
    const Purpose purpose;
    std::optional<ChartCompiler> compiler;
    std::shared_ptr<const VectorPortrayal> sharedPortrayal;

    const ChartCompiler& prepareCompiler(const ChartSources& sources, std::stop_token stop,
                                         Priority priority, bool needsVector, bool parallelIndexReads = false) {
        if (!compiler && !needsVector && !sources.featureDatabase.empty() && !sources.enableNoaa &&
            sources.localInputs.empty() && sources.localCells.empty() && !sources.providers.empty() &&
            std::ranges::all_of(sources.providers, isRasterProvider)) {
            throw std::runtime_error("Raster charts do not supply records for --feature-db");
        }
        if (!compiler || (needsVector && !compiler->vectorReady())) {
            pool.submit(priority, [&] {
                if (!compiler) compiler.emplace(pool, sources, stop, std::move(sharedPortrayal));
                if (needsVector) compiler->prepareVector(sources, stop, parallelIndexReads, purpose);
                compiler->updateSafety(sources, stop, needsVector);
            }).get();
        } else {
            compiler->updateSafety(sources, stop, needsVector);
        }
        return *compiler;
    }
};

ChartLoader::ChartLoader(WorkerPool& pool, Purpose purpose) : impl_(std::make_unique<Impl>(pool, purpose)) {}
ChartLoader::~ChartLoader() = default;

void ChartLoader::reusePortrayal(const ChartLoader& prepared) {
    if (!impl_->compiler && prepared.impl_->compiler && impl_->purpose == prepared.impl_->purpose) {
        impl_->sharedPortrayal = prepared.impl_->compiler->vectorPortrayal();
    }
}

bool ChartLoader::isCurrentGeneration(const Chart& chart) const {
    if (!impl_->compiler || !chart.generation) return false;
    const auto& version = chart.generation->version();
    const auto& cache = impl_->compiler->cacheDirectory();
    const auto matches = [&](std::string_view identity) {
        const auto head = impl_->compiler->inventory().active("installed", identity, false);
        return head && DatasetVersionRef{datasetSourceRecord(cache, portablePathText(head->cell.source)),
            head->cell.provider == ChartProvider::noaa ? std::string{} : head->cell.member, head->cell.fingerprint} == version;
    };
    // A local chart's key and version both name its source's cache record.
    return matches(chart.id()) || matches(recordInventoryKey(version.source, version.member));
}

namespace {

template <class Deliver>
void prepareLocalCells(WorkerPool& pool, const ChartCompiler& compiler,
                       const std::vector<const ChartInventoryCell*>& cells, Priority priority,
                       std::stop_token stop, CellCancellation* cancellation, const ChartMeshRequest& request,
                       Deliver deliver) {
    PreparationBatch batch(pool);
    batch.run(cells.size(), stop, [&](std::size_t index) {
        if (cancellation && cancellation->cancelled(cells[index]->id())) {
            batch.complete(index, {});
            return true;
        }
        batch.post(index, priority, [&, index] {
            const auto& cell = *cells[index];
            std::stop_source either;
            const std::stop_callback batchStop(stop, [&] { either.request_stop(); });
            const std::stop_callback cellStop(cancellation ? cancellation->token(cell.id()) : std::stop_token{},
                                              [&] { either.request_stop(); });
            return PreparationResult{.chart = loadInventoryCell(cell, compiler, either.get_token(), request)};
        });
        return true;
    }, [&](std::size_t index, PreparationResult result) {
        if (cancellation && cancellation->cancelled(cells[index]->id())) result = {};
        deliver(index, std::move(result));
        return true;
    });
}

template <class EnsureCompiler, class Deliver>
void prepareRemote(WorkerPool& pool, const ChartSources& sources, const std::vector<std::string>& cells,
                 std::stop_token stop, bool warmOnly, Priority priority, EnsureCompiler ensureCompiler, Deliver deliver,
                 CellCancellation* cancellation = nullptr) {
    if (cells.empty() || stop.stop_requested()) return;
    const bool needsVector = std::ranges::any_of(cells, [&](const auto& id) {
        const auto* provider = remoteProviderCell(sources, id);
        return !provider || !isRasterProvider(provider->provider);
    });
    std::vector<bool> retried(cells.size());
    // Refreshes hold a cell lock and a staged archive until preparation commits them.
    const std::size_t ahead = pool.size() + (sources.refresh ? 0 : sources.downloadJobs);
    // Ready transfers can finish in any order. Do not start several dense
    // OSEA decoders that cannot fit together: the short worker reservation
    // timeout would discard the centre tile while a neighbour was spooling.
    // Defer admission in the coordinator, keeping workers free for other jobs.
    const auto temporary = sources.resources ? sources.resources->snapshot().budget.temporaryBytes : 0;
    const auto budget = priority < Priority::visibleBasemap ? temporary : ResourceSnapshot::optionalCapacity(temporary);
    std::atomic_size_t decoding{};
    std::vector<std::size_t> charges(cells.size());
    PreparationBatch batch(pool, ahead);
    RemoteDownloads downloads(sources, cells, ahead, &batch, priority, stop, cancellation);
    const auto& compiler = ensureCompiler(priority, needsVector);
    batch.run(cells.size(), stop, [&](std::size_t index) {
        const auto* provider = remoteProviderCell(sources, downloads.cell(index));
        std::size_t bytes{};
        // Full-cell display (including offline snapshots) spools the same
        // decoder frames as a viewport request and must share its budget.
        if (budget && provider && provider->osea) {
            bytes = oseaSliceReservation(provider->osea->length);
            const auto busy = decoding.load();
            if (busy && bytes > budget - std::min(busy, budget)) return false;
        }
        auto source = downloads.take(index, retried[index]);
        if (!source) return false;
        const auto sourceIndex = downloads.originalIndex(index);
        const auto& cell = cells[sourceIndex];
        if (cancellation && cancellation->cancelled(cell)) {
            batch.complete(index, {});
            return true;
        }
        if (source->error) {
            const auto installed = compiler.inventory().active("installed", cell, /*includeCoverage=*/false);
            if (!installed || installed->generationManifest.empty()) {
                batch.complete(index, {.error = std::move(source->error), .downloadFailed = true});
                return true;
            }
        }
        // Transfers finish out of order. Give the lead coverage mesh the
        // next free worker without blocking ready detail on a slow transfer.
        const auto workPriority = priority == Priority::visibleChart && sourceIndex == 0 && sources.meshRequest.viewport
            ? Priority::firstVisibleChart : priority;
        charges[index] = bytes;
        decoding += bytes;
        batch.post(index, workPriority, [&, index, sourceIndex, download = std::move(*source)]() mutable {
            checkStop(stop);
            const auto& cell = cells[sourceIndex];
            const auto saved = remoteArchive(sources, cell);
            if (warmOnly && !fs::is_regular_file(saved) && !compiler.inventory().active("installed", cell, /*includeCoverage=*/false)) {
                return PreparationResult{};
            }
            // Stop with the batch or when the view no longer shows this cell.
            std::stop_source either;
            const std::stop_callback batchStop(stop, [&] { either.request_stop(); });
            std::optional<std::stop_callback<std::function<void()>>> cellStop;
            if (cancellation) cellStop.emplace(cancellation->token(cell), [&] { either.request_stop(); });
            const auto token = either.get_token();
            try {
                if (download.error) {
                    // Take the same cross-process cell lock used for publication
                    // before resolving the head and opening its generation lease.
                    const CacheLock lock(saved.string() + ".lock", token);
                    const auto installed = compiler.inventory().active("installed", cell, /*includeCoverage=*/false);
                    if (!installed || installed->generationManifest.empty()) {
                        return PreparationResult{.error = std::move(download.error), .downloadFailed = true};
                    }
                    auto chart = loadPublished(compiler, *installed, token, sources.meshRequest, warmOnly);
                    return PreparationResult{.chart = std::move(chart), .warmed = warmOnly,
                                             .refreshFailure = "Using the installed ENC after a download failure"};
                }
                const auto* provider = remoteProviderCell(sources, cell);
                // The transfer already validated the RAR. Disk read-ahead
                // needs only that archive. Extract its KAP panels when a
                // page is requested, avoiding a second 128 MiB decoder here.
                // Keep a verified pack as disk read-ahead when its decoder
                // would always exceed the optional-work ceiling.
                if (warmOnly && provider && (provider->provider == ChartProvider::peru ||
                    (provider->osea && charges[index] > budget))) {
                    return PreparationResult{.warmed = true, .refreshFailure = std::move(download.refreshFailure)};
                }
                // This slot belongs to its worker until delivery. Release the
                // unused decoder charge as soon as the spool is complete.
                const auto decoderFinished = [&](std::size_t retained) {
                    auto& charge = charges[index];
                    if (charge <= retained) return;
                    decoding -= std::exchange(charge, retained) - retained;
                    batch.wake();
                };
                auto chart = provider
                    ? loadProviderCell(sources, compiler, *provider, token, warmOnly, download.refreshFailure,
                                       false, decoderFinished)
                    : loadNoaa(sources, compiler, cell, token, download.refreshFailure,
                               download.staged.get(), warmOnly, download.downloadedAlias);
                if (download.checked && !token.stop_requested()) {
                    noteRefresh(saved, download.refreshFailure);
                    if (!download.refreshFailure.empty()) {
                        observeLifecycle(compiler.inventory(), {"installed", cell, {}},
                                         {SourceFreshness::failed, {}, download.refreshFailure});
                    } else if (chart && chart->generation) {
                        observeLifecycle(compiler.inventory(), {"installed", cell, chart->generation->version().fingerprint},
                                         {SourceFreshness::current});
                    }
                }
                return PreparationResult{.chart = std::move(chart), .warmed = warmOnly,
                                         .refreshFailure = std::move(download.refreshFailure)};
            } catch (const std::exception& failure) {
                if (download.checked) {
                    const bool cancelled = token.stop_requested();
                    const auto retry = cancelled ? 0 : (refreshNow() + sources.cellRefresh.retryAfter).time_since_epoch().count();
                    observeLifecycle(compiler.inventory(), {"installed", cell, {}},
                                     {cancelled ? SourceFreshness::cancelled : SourceFreshness::failed,
                                      {}, failure.what(), {}, 0, retry});
                }
                if (token.stop_requested()) {
                    if (!stop.stop_requested()) return PreparationResult{};
                    throw;
                }
                if (download.checked) noteRefresh(saved, failure.what());
                if (remoteProviderCell(sources, cell)) throw;
                if (!download.staged || download.staged->archive == saved) {
                    if (!download.downloadedAlias) throw;
                    const auto installed = compiler.inventory().active("installed", cell, /*includeCoverage=*/false);
                    if (!installed || installed->generationManifest.empty()) throw;
                }
                download.staged.reset(); // Release the source lock before opening the current generation.
                auto chart = loadNoaa(sources, compiler, cell, token, download.refreshFailure, nullptr, warmOnly);
                return PreparationResult{.chart = std::move(chart), .warmed = warmOnly, .refreshFailure = failure.what()};
            }
        });
        return true;
    }, [&](std::size_t index, PreparationResult result) {
        decoding -= std::exchange(charges[index], 0);
        const auto& cell = downloads.cell(index);
        if (cancellation && cancellation->cancelled(cell)) {
            // The view moved away; its chart is no longer wanted.
            result = {};
        } else if (result.error && !memoryLimited(result.error) && !result.downloadFailed && !warmOnly && !sources.offline &&
            !sources.refresh && !retried[index]) {
            retried[index] = true;
            downloads.replace(index);
            return false;
        }
        if (sources.refreshStatus && (!result.refreshFailure.empty() || result.error)) {
            const auto status = readRefreshStatus(remoteChartArchive(sources, cell));
            if (!status.failure.empty()) sources.refreshStatus(cell, status);
            else if (!result.refreshFailure.empty()) {
                auto failure = status;
                failure.failure = result.refreshFailure;
                sources.refreshStatus(cell, std::move(failure));
            }
        }
        deliver(downloads.originalIndex(index), std::move(result));
        downloads.advance(index);
        return true;
    });
}

} // namespace

void ChartLoader::prefetchLocal(const ChartSources& sources, const std::vector<const ChartInventoryCell*>& cells,
                                const std::function<void(Chart)>& onChart, std::stop_token stop) {
    if (cells.empty() || stop.stop_requested()) return;
    const auto& compiler = impl_->prepareCompiler(sources, stop, Priority::nearbyChart, true);
    prepareLocalCells(impl_->pool, compiler, cells, Priority::nearbyChart, stop, nullptr, sources.meshRequest,
        [&](std::size_t, PreparationResult result) {
            if (result.chart && !stop.stop_requested()) onChart(std::move(*result.chart));
        });
}

void ChartLoader::prefetchRemote(const ChartSources& sources, const std::vector<std::string>& cells,
                               const std::function<void(Chart)>& onChart, std::stop_token stop,
                               CellCancellation* cancellation) {
    prepareRemote(impl_->pool, sources, cells, stop, false, Priority::nearbyChart,
        [&](Priority priority, bool needsVector) -> const ChartCompiler& {
            return impl_->prepareCompiler(sources, stop, priority, needsVector);
        },
        [&](std::size_t, PreparationResult result) {
            if (result.chart && !stop.stop_requested()) onChart(std::move(*result.chart));
        }, cancellation);
}

std::optional<Chart> ChartLoader::readPreparedPage(const ChartSources& sources, const std::string& id,
                                                    ChartMeshRequest request, std::stop_token stop) {
    if (!impl_->compiler || !impl_->compiler->vectorReady() || !request.viewport || stop.stop_requested()) return {};
    const auto& compiler = *impl_->compiler;
    request.preparedOnly = true;
    request.metadataOnly = false;
    return impl_->pool.submit(Priority::nearbyChart, [&]() -> std::optional<Chart> {
        if (stop.stop_requested()) return {};
        const auto head = compiler.inventory().active("installed", id, false);
        if (!head || head->generationManifest.empty()) return {};
        if (head->cell.provider == ChartProvider::openseamap) {
            const auto* cell = remoteProviderCell(sources, id);
            if (!cell || head->providerFingerprint != cell->version()) return {};
        } else if (head->cell.provider != ChartProvider::noaa) {
            return {};
        }
        return loadPublished(compiler, *head, stop, request);
    }).get();
}

void ChartLoader::warmRasterTiles(std::span<const std::string> cells, ChartMeshRequest request,
                                  std::stop_token stop) {
    if (!impl_->compiler || !request.viewport || !request.viewport->rasterRequired) return;
    const auto& compiler = *impl_->compiler;
    request.rasterPass = RasterPass::readAhead;
    request.metadataOnly = false;
    // Reuse this compiler's cache and immutable installed generations. Yield
    // the pool between sheets so visible work can run even with one worker.
    for (const auto& id : cells) {
        if (stop.stop_requested() || (compiler.resources() && compiler.resources()->snapshot().pressured())) break;
        impl_->pool.submit(Priority::nearbyChart, [&] {
            if (stop.stop_requested()) return;
            const auto active = compiler.inventory().active("installed", id, false);
            if (active && active->standard == InventoryStandard::bsbKap && !active->generationManifest.empty()) {
                loadPublishedRaster(*active, compiler.cacheDirectory(), request, false,
                                    compiler.portrayalRevision(), compiler.resources(), stop, &compiler.rasterCache());
            }
        }).get();
    }
}

void ChartLoader::warmRemote(const ChartSources& sources, const std::vector<std::string>& cells,
                           const std::function<void(const std::string&)>& onWarmed, std::stop_token stop,
                           CellCancellation* cancellation) {
    if (cells.empty() || stop.stop_requested()) return;
    if (!impl_->compiler && sources.offline && std::ranges::none_of(cells, [&](const auto& cell) {
        const auto* provider = remoteProviderCell(sources, cell);
        if (provider && provider->installedOnly()) return true;
        return fs::is_regular_file(remoteArchive(sources, cell));
    })) return;
    bool reportedFailure = false;
    prepareRemote(impl_->pool, sources, cells, stop, true, Priority::nearbyChart,
        [&](Priority priority, bool needsVector) -> const ChartCompiler& {
            return impl_->prepareCompiler(sources, stop, priority, needsVector);
        },
        [&](std::size_t index, PreparationResult result) {
            if (result.error && !reportedFailure) {
                try {
                    std::rethrow_exception(result.error);
                } catch (const std::exception& failure) {
                    std::osyncstream(std::cerr) << "ENC preparation: " << failure.what() << '\n';
                    reportedFailure = true;
                }
            }
            if (result.warmed) onWarmed(cells[index]);
        }, cancellation);
}

static std::size_t cachedDecoderBytes(const ChartSources& sources, const std::string& id) {
    const auto* cell = remoteProviderCell(sources, id);
    return cell && cell->osea ? oseaSliceReservation(cell->osea->length) : 0;
}

#ifdef BBN_HAS_FEATURE_DATABASE
#ifdef __linux__
static bool groupSyncAvailable() {
    // Earlier kernels cannot report writeback errors from syncfs.
    struct utsname info {};
    unsigned major{}, minor{};
    return !::uname(&info) && std::sscanf(info.release, "%u.%u", &major, &minor) == 2 &&
           (major > 5 || (major == 5 && minor >= 8));
}

// Build new generations privately. The staging directory owns all artifacts
// until writeback completes. A crash before the barrier cannot leave a torn
// source or ledger at a reusable generation path.
class GroupStaging {
    std::optional<TemporaryDirectory> directory_;
    int fd_{-1};
public:
    explicit GroupStaging(const fs::path& root) {
        if (!groupSyncAvailable()) return;
        directory_.emplace(root);
        fd_ = ::open(directory_->path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "Open generation staging");
    }
    ~GroupStaging() { if (fd_ >= 0) ::close(fd_); }
    [[nodiscard]] bool active() const { return fd_ >= 0; }
    void prepare(std::span<InitialCell> cells) const {
        if (directory_) for (auto& cell : cells) cell.stagingRoot = directory_->path();
    }
    // Writeback also covers feature commits made without a WAL sync.
    void publish(std::span<const InitialCell> cells, std::stop_token stop, bool always = false) const {
        if (!always && std::ranges::none_of(cells, [](const auto& cell) { return !cell.stagingRoot.empty(); })) return;
        {
            prep::Timer timer(prep::groupSync);
            while (::syncfs(fd_) != 0) {
                if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "Sync generation group");
            }
        }
        for (const auto& cell : cells) {
            if (cell.stagingRoot.empty()) continue;
            checkStop(stop);
            const auto& target = cell.generation->bundle();
            fs::rename(cell.stagingRoot / target.filename(), target);
        }
        syncGenerationDirectory(directory_->path(), directory_->path());
    }
};
#endif

// A fresh index commits the whole group in one transaction per shard.
// Otherwise each cell commits without a WAL sync before the group writeback.
static void importInitialGroup(const ChartCompiler& compiler, const ChartSources& cached,
                            std::span<const std::string> group, std::stop_token stop, Priority priority,
                            bool fresh) {
#ifdef __linux__
    GroupStaging staging(compiler.cacheDirectory());
    if (!fresh && !staging.active()) throw std::logic_error("Deferred feature commits require a group sync");
#else
    if (!fresh) throw std::logic_error("Deferred feature commits require a group sync");
#endif
    std::vector<InitialCell> cells(group.size());
#ifdef __linux__
    staging.prepare(cells);
#endif
    const auto prepare = [&](const FeatureStore::GroupWriter* write) {
        CachedPreparationWindow memory(cached.resources ? cached.resources->snapshot().budget.temporaryBytes : 0);
        PreparationBatch jobs(compiler.workers());
        jobs.run(group.size(), stop, [&](std::size_t i) {
            if (!memory.admit(cachedDecoderBytes(cached, group[i]))) return false;
            jobs.post(i, priority, [&, i] {
                std::string failure;
                cells[i].write = write;
                if (const auto* cell = remoteProviderCell(cached, group[i])) {
                    loadProviderCell(cached, compiler, *cell, stop, true, failure, true, {}, &cells[i]);
                } else {
                    loadNoaa(cached, compiler, normalizeNoaaCell(group[i]), stop, failure, nullptr, true, false, &cells[i]);
                }
                if (!cells[i].generation) throw std::runtime_error("Incomplete initial chart");
                return PreparationResult{};
            });
            return true;
        }, [&](std::size_t i, PreparationResult result) {
            memory.release(cachedDecoderBytes(cached, group[i]));
            if (result.error) std::rethrow_exception(result.error);
            return true;
        });
        if (!write) compiler.featureStore()->commitDeferred();
#ifdef __linux__
        checkStop(stop);
        staging.publish(cells, stop, !fresh);
#endif
        // All children (including each bundle) are durable. Flush both
        // shared ancestors once, still inside the rollback boundary.
        checkStop(stop);
        syncGenerationDirectory(compiler.cacheDirectory() / generationDirectory, compiler.cacheDirectory());
    };
    if (fresh) {
        compiler.featureStore()->stageGroup([&](const FeatureStore::GroupWriter& write) { prepare(&write); }, stop);
    } else {
        prepare(nullptr);
    }
    // Share one WAL commit while every generation and source lease is held.
    // Any conflict rolls back the whole group before the individual retry.
    std::vector<InventoryStore::Activation> activations;
    activations.reserve(cells.size());
    for (const auto& cell : cells) {
        activations.push_back({cell.revision, 0, cell.coverage, cell.observations});
    }
    prep::Timer timer(prep::activate);
    if (!compiler.inventory().activateGroup(activations, stop)) {
        throw std::runtime_error("Superseded initial chart");
    }
}

#ifdef __linux__
// Only new cells with a cached source can join a group. Everything else
// keeps the individual path, including updates of installed cells.
static bool groupableCachedCell(const ChartCompiler& compiler, const ChartSources& cached, const std::string& id) {
    std::string identity;
    if (const auto* cell = remoteProviderCell(cached, id)) {
        if (cell->provider != ChartProvider::openseamap || !cell->osea ||
            !fs::is_regular_file(providerPackagePath(compiler.cacheDirectory(), *cell))) return false;
        identity = cell->id();
    } else {
        if (!id.starts_with("US") || id.size() != 8) return false;
        identity = normalizeNoaaCell(id);
        if (!fs::is_regular_file(compiler.cacheDirectory() / "noaa" / (identity + ".zip"))) return false;
    }
    return !compiler.inventory().active("installed", identity, false);
}

// syncfs on the cache directory must also write back the default index.
static bool sharesCacheFilesystem(const fs::path& cacheDirectory) {
    platform::FileInfo root{};
    if (platform::stat(cacheDirectory, &root)) return false;
    std::error_code error;
    for (fs::directory_iterator entry(cacheDirectory, error), end; !error && entry != end; entry.increment(error)) {
        if (!entry->path().filename().string().starts_with("features.sqlite")) continue;
        platform::FileInfo file{};
        if (platform::stat(entry->path(), &file) || file.st_dev != root.st_dev) return false;
    }
    return !error;
}
#endif
#endif

void ChartLoader::warmCached(const ChartSources& sources, std::span<const ChartInventoryCell* const> local,
                             std::span<const std::string> remote,
                             const std::function<void(const std::string&, std::exception_ptr)>& onFinished,
                             std::stop_token stop, Priority priority) {
    if ((local.empty() && remote.empty()) || stop.stop_requested()) return;
    const bool parallelIndexReads = impl_->pool.size() > 1 &&
        ((sources.meshRequest.verifyFrames && priority == Priority::visibleChart) ||
         (priority == Priority::nearbyChart && impl_->purpose == Purpose::display));
#ifdef BBN_HAS_FEATURE_DATABASE
    const bool initial = parallelIndexReads && impl_->purpose == Purpose::preparation && local.empty() &&
        remote.size() >= 64 && sources.featureDatabase.empty() &&
        !fs::exists(sources.cacheDirectory / "features.sqlite") &&
        std::ranges::all_of(remote, [&](const auto& id) {
            const auto* cell = remoteProviderCell(sources, id);
            return cell ? cell->provider == ChartProvider::openseamap && cell->osea
                        : id.starts_with("US") && id.size() == 8;
        });
    if (sources.profilePreparation && impl_->purpose == Purpose::preparation)
        std::clog << "Cached ENC import | " << (initial ? "grouped candidate" : "individual") << '\n';
#endif
    const auto& compiler = impl_->prepareCompiler(sources, stop, priority, true, parallelIndexReads);
    auto cached = sources;
    cached.offline = true;
    cached.meshRequest = {};
    cached.meshRequest.verifyFrames = sources.meshRequest.verifyFrames;
#ifdef BBN_HAS_FEATURE_DATABASE
    // Keep callbacks outside the retry boundary. A failed group can have
    // durable feature rows, but only activated cells may report success.
    // NOAA archives can contain many coverage parts and larger records.
    const auto groupSize = [](std::span<const std::string> cells) -> std::size_t {
        return std::ranges::all_of(cells, isCommunityChart) ? 192 : 64;
    };
    if (initial) {
        const auto size = groupSize(remote);
        bool importing = false;
        do {
            const auto group = remote.first(std::min(size, remote.size()));
            try {
                if (!importing) {
                    if (!compiler.beginInitialImport()) {
                        if (sources.profilePreparation) std::clog << "Cached ENC import | individual fallback\n";
                        break;
                    }
                    if (sources.profilePreparation)
                        std::clog << "Cached ENC group size " << size << '\n';
                }
                importing = true;
                importInitialGroup(compiler, cached, group, stop, priority, true);
            } catch (const std::exception& error) {
                if (!stop.stop_requested()) {
                    std::osyncstream(std::clog) << "Resuming individual preparation after " << error.what() << '\n';
                }
                break;
            }
            remote = remote.subspan(group.size());
            try {
                for (const auto& id : group) onFinished(id, {});
            } catch (...) {
                compiler.featureStore()->endInitialImport();
                throw;
            }
        } while (!remote.empty() && !stop.stop_requested());
        if (importing) compiler.featureStore()->endInitialImport();
        if (remote.empty() || stop.stop_requested()) return;
    }
#ifdef __linux__
    // With an existing index, new cells still share one writeback per group.
    // Installed, uncached and other cells keep the individual path below.
    std::vector<std::string> individual;
    if (parallelIndexReads && impl_->purpose == Purpose::preparation && remote.size() >= 64 &&
        sources.featureDatabase.empty() && groupSyncAvailable() && sharesCacheFilesystem(compiler.cacheDirectory())) {
        std::vector<std::string> pending;
        for (const auto& id : remote) (groupableCachedCell(compiler, cached, id) ? pending : individual).push_back(id);
        if (pending.size() >= 64) {
            const auto size = groupSize(pending);
            if (sources.profilePreparation)
                std::clog << "Cached ENC import | " << pending.size() << " new cells in groups of " << size << '\n';
            compiler.deferFeatureCommits(true);
            try {
                std::span<const std::string> rest(pending);
                // A failed group retries individually. Repeated failures
                // suggest a shared cause, so stop grouping after the second.
                for (int failures = 0; !rest.empty() && failures < 2 && !stop.stop_requested();) {
                    const auto group = rest.first(std::min(size, rest.size()));
                    rest = rest.subspan(group.size());
                    try {
                        importInitialGroup(compiler, cached, group, stop, priority, false);
                    } catch (const std::exception& error) {
                        if (!stop.stop_requested()) {
                            std::osyncstream(std::clog) << "Preparing " << group.size()
                                << " cells individually after " << error.what() << '\n';
                        }
                        // Unpublished rows stay for the retry, and an earlier
                        // shared commit failure must not fail the next group.
                        try {
                            compiler.featureStore()->commitDeferred();
                        } catch (const std::exception&) {
                        }
                        individual.insert(individual.end(), group.begin(), group.end());
                        ++failures;
                        continue;
                    }
                    for (const auto& id : group) onFinished(id, {});
                }
                individual.insert(individual.end(), rest.begin(), rest.end());
            } catch (...) {
                try {
                    compiler.deferFeatureCommits(false);
                } catch (const std::exception& error) {
                    std::osyncstream(std::clog) << "Chart feature index sync: " << error.what() << '\n';
                }
                throw;
            }
            // Individual activations may retain rows of a failed group.
            compiler.deferFeatureCommits(false);
            remote = individual;
            if ((local.empty() && remote.empty()) || stop.stop_requested()) return;
        }
    }
#endif
#endif
    const auto warmRemoteCell = [&](const std::string& id) {
        std::string failure;
        if (const auto* provider = remoteProviderCell(cached, id); provider &&
            !isRasterProvider(provider->provider) &&
            fs::is_regular_file(providerPackagePath(compiler.cacheDirectory(), *provider))) {
            loadProviderCell(cached, compiler, *provider, stop, true, failure, true);
            if (!failure.empty()) throw std::runtime_error(failure);
        } else if (const auto installed = compiler.inventory().active("installed", id, false);
                   installed && !installed->generationManifest.empty() && !isRasterProvider(installed->cell.provider)) {
            if (cached.meshRequest.verifyFrames && installed->cell.provider == ChartProvider::noaa) {
                loadNoaa(cached, compiler, normalizeNoaaCell(id), stop, failure, nullptr, true);
            } else {
                loadPublished(compiler, *installed, stop, cached.meshRequest, true);
            }
        } else {
            loadNoaa(cached, compiler, normalizeNoaaCell(id), stop, failure, nullptr, true);
        }
    };
    const bool limitDecoders = parallelIndexReads && cached.resources;
    CachedPreparationWindow memory(limitDecoders ? cached.resources->snapshot().budget.temporaryBytes : 0,
                                   priority == Priority::nearbyChart);
    const auto decoder = [&](std::size_t index) {
        return limitDecoders && index >= local.size() ? cachedDecoderBytes(cached, remote[index - local.size()]) : 0;
    };
    PreparationBatch batch(impl_->pool);
    batch.run(local.size() + remote.size(), stop, [&](std::size_t index) {
        if (!memory.admit(decoder(index))) return false;
        batch.post(index, priority, [&, index] {
            checkStop(stop);
            if (index < local.size()) {
                const auto& cell = *local[index];
                loadLocalGeneration(compiler, cell.source, cell.member, cell.archiveIndex, cell.fingerprint,
                                    stop, cached.meshRequest, true);
            } else {
                warmRemoteCell(remote[index - local.size()]);
            }
            return PreparationResult{};
        });
        return true;
    }, [&](std::size_t index, PreparationResult result) {
        memory.release(decoder(index));
        if (!stop.stop_requested()) {
            onFinished(index < local.size() ? local[index]->id() : remote[index - local.size()], result.error);
        }
        return true;
    });
}

void ChartLoader::stream(const ChartSources& inputSources, const std::function<void(Chart)>& onChart,
                         const std::function<void(LoadProgress)>& onProgress, std::stop_token stop,
                         CellCancellation* cancellation) {
    if (stop.stop_requested()) {
        return;
    }

    auto sources = inputSources;
    const auto requestedProviders = requestedProviderCatalogues(sources);
    if (!requestedProviders.empty() && !sources.providerCatalogue) {
        sources.providerCatalogue = loadProviderCatalogues(sources, requestedProviders, stop);
    }
    std::size_t failures = 0;
    std::vector<std::string> errors;
    auto attempt = [&](const auto& work) {
        if (!stop.stop_requested()) {
            try {
                work();
            } catch (const std::exception& error) {
                if (!stop.stop_requested()) {
                    ++failures;
                    constexpr std::size_t displayedErrors = 3;
                    if (errors.size() < displayedErrors) {
                        errors.emplace_back(error.what());
                    }
                }
            }
        }
    };
    auto progress = [&](std::size_t completed, std::size_t total, std::string label = {}) {
        if (onProgress && !stop.stop_requested()) {
            onProgress({completed, total, std::move(label)});
        }
    };

    std::vector<std::string> cells;
    std::set<std::string> seen;
    auto addCell = [&](std::string name) {
        if (seen.insert(name).second) {
            cells.push_back(std::move(name));
        }
    };
    for (const auto& name : sources.noaaCells) {
        attempt([&] { addCell(normalizeNoaaCell(name)); });
    }
    for (const auto& id : sources.remoteCells) {
        attempt([&] { if (!remoteProviderCell(sources, id)) throw std::invalid_argument("Unknown chart cell: " + id);
                      addCell(id); });
    }
    const auto noaaIndex = sources.cacheDirectory / "noaa" / "catalog-v1.txt";
    const bool useInstalledNoaa = sources.optionalAreaCoverage && sources.area && sources.enableNoaa &&
                                  !fs::exists(noaaIndex);
    if (useInstalledNoaa) {
        // Without an offline catalogue, installed generations still have indexed coverage.
        const auto inventoryPath = sources.cacheDirectory / "chart-inventory.sqlite";
        if (fs::is_regular_file(inventoryPath)) {
            const auto& area = *sources.area;
            const Bounds view{area.west, area.south, area.east < area.west ? area.east + 360 : area.east, area.north};
            const InventoryStore inventory(inventoryPath);
            for (const auto& revision : inventory.candidates("installed", view, ChartProvider::noaa,
                                                             InventoryCoverage::none)) {
                if (revision.status != InventoryStatus::withdrawn && !revision.generationManifest.empty()) {
                    addCell(revision.identity);
                }
            }
        }
    }
    if (sources.area && sources.enableNoaa && requestedProviders.empty() && !useInstalledNoaa) {
        progress(0, 0, "Finding NOAA cells for this area");
        attempt([&] {
            auto matches = withNoaaCatalogueRefresh(sources.cacheDirectory, sources.catalogueRefresh,
                sources.offline, stop, [&](bool refresh) {
                    refresh |= sources.refresh && sources.catalogueRefresh.manualSince == RefreshTime{};
                    if (!sources.areaView && !sources.optionalAreaCoverage) {
                        return noaaCellsForArea(*sources.area, sources.cacheDirectory, refresh, sources.offline, stop);
                    }
                    auto viewport = sources.areaView.value_or(ChartViewport{*sources.area, 6});
                    viewport.area = *sources.area;
                    return noaaCellsForViewport(viewport, sources.cacheDirectory, refresh, sources.offline, stop);
                }, [&](std::string) {
                    if (sources.refreshStatus) sources.refreshStatus("NOAA catalogue", readRefreshStatus(noaaIndex));
                });
            if (matches.empty() && !sources.optionalAreaCoverage && !stop.stop_requested()) {
                throw std::runtime_error("No NOAA ENC cells overlap the requested area");
            }
            for (auto& cell : matches) {
                addCell(std::move(cell));
            }
        });
    }

    if (sources.area && !requestedProviders.empty() && sources.providerCatalogue) {
        attempt([&] {
            auto viewport = sources.areaView.value_or(ChartViewport{*sources.area, 6});
            viewport.area = *sources.area;
            const bool includeNoaa = noaaCatalogueForView(sources, requestedProviders);
            std::vector<ChartInventoryCell> advertised;
            appendViewportCells(advertised, *sources.providerCatalogue, sources.cacheDirectory, viewport);
            ChartViewSelection selection;
            try {
                const auto select = [&](bool refresh) {
                    return chartCellsForViewportAndNearby(viewport, advertised, sources.cacheDirectory, includeNoaa,
                                                          refresh, sources.offline, stop, 0);
                };
                selection = includeNoaa ? withNoaaCatalogueRefresh(sources.cacheDirectory, sources.catalogueRefresh,
                                                                    sources.offline, stop, select) : select(false);
            } catch (const std::exception& failure) {
                if (!includeNoaa || advertised.empty() || stop.stop_requested()) throw;
                std::osyncstream(std::cerr) << "NOAA catalog: " << failure.what() << '\n';
                selection = chartCellsForViewportAndNearby(viewport, advertised, sources.cacheDirectory, false,
                                                           false, sources.offline, stop, 0);
            }
            for (const auto& cell : selection.visible) addCell(cell);
            if (cells.empty() && !sources.optionalAreaCoverage && !stop.stop_requested()) {
                throw std::runtime_error("No usable chart cells overlap the requested area");
            }
        });
    }
    if (cancellation) {
        // NOAA and regional sources are passed separately, but viewport
        // selection ranks them together by coverage and screen position.
        std::ranges::stable_sort(cells, {}, [&](const auto& cell) { return cancellation->rank(cell); });
    }
    std::set<fs::path> local;
    for (const auto& input : sources.localInputs) {
        attempt([&] {
            const auto found = listLocalChartInputs(input, stop);
            local.insert(found.begin(), found.end());
        });
    }
    const std::size_t total = cells.size() + local.size() + sources.localCells.size();
    std::size_t completed = 0;
    const auto ensureCompiler = [&](Priority priority, bool needsVector) -> const ChartCompiler& {
        if (needsVector && (!impl_->compiler || !impl_->compiler->vectorReady())) {
            progress(completed, total, "Preparing portrayal catalogue");
        }
        return impl_->prepareCompiler(sources, stop, priority, needsVector);
    };
    const auto publish = [&](std::string_view cell, PreparationResult result) {
        if (result.error) {
            attempt([&] {
                try {
                    std::rethrow_exception(result.error);
                } catch (const ResourcePressure& error) {
                    if (sources.resourceLimited) sources.resourceLimited(cell, error.what());
                    throw;
                }
            });
        } else if (result.chart && !stop.stop_requested()) {
            onChart(std::move(*result.chart));
        }
        ++completed;
    };
    if (!sources.localCells.empty() && !stop.stop_requested()) {
        const auto& compiler = ensureCompiler(Priority::visibleChart, true);
        progress(completed, total, sources.localCells.front()->cell);
        prepareLocalCells(impl_->pool, compiler, sources.localCells, Priority::visibleChart, stop, cancellation,
            sources.meshRequest,
            [&](std::size_t index, PreparationResult result) {
                publish(sources.localCells[index]->id(), std::move(result));
                if (index + 1 < sources.localCells.size()) progress(completed, total, sources.localCells[index + 1]->cell);
            });
    }
    if (!cells.empty() && !stop.stop_requested()) {
        prepareRemote(impl_->pool, sources, cells, stop, false, Priority::visibleChart,
            [&](Priority priority, bool needsVector) -> const ChartCompiler& {
                const auto& compiler = ensureCompiler(priority, needsVector);
                progress(completed, total, cells.front());
                return compiler;
            },
            [&](std::size_t index, PreparationResult result) {
                publish(cells[index], std::move(result));
                if (index + 1 < cells.size()) progress(completed, total, cells[index + 1]);
            }, cancellation);
    }
    const std::vector<fs::path> paths(local.begin(), local.end());
    for (std::size_t index = 0; index < paths.size() && !stop.stop_requested();) {
        const auto& compiler = ensureCompiler(Priority::visibleChart, true);
        const auto& path = paths[index];
        progress(completed, total, path.filename().string());
        if (path.extension() != ".000") {
            attempt([&] { streamLocalArchive(path, compiler, impl_->pool, onChart, stop, sources.meshRequest); });
            ++completed;
            ++index;
            continue;
        }

        // A ZIP can contain many independent cells of its own. Orchestrate
        // each ZIP on the caller so it can use the same worker pool.
        const auto first = index;
        while (index < paths.size() && paths[index].extension() == ".000") ++index;
        const auto count = index - first;
        PreparationBatch batch(impl_->pool);
        batch.run(count, stop, [&](std::size_t offset) {
            batch.post(offset, Priority::visibleChart, [&, offset] {
                return PreparationResult{.chart = loadLocalCell(paths[first + offset], compiler, stop, sources.meshRequest)};
            });
            return true;
        }, [&](std::size_t offset, PreparationResult result) {
            publish(paths[first + offset].string(), std::move(result));
            if (offset + 1 < count) progress(completed, total, paths[first + offset + 1].filename().string());
            return true;
        });
    }
    if (stop.stop_requested()) {
        return;
    }
    // All preparation workers have returned. Drain the writer once, outside
    // the generation and inventory locks, before the headless loader exits.
    if (sources.meshRequest.rasterPass == RasterPass::prepare && impl_->compiler &&
        !impl_->compiler->rasterCache().flushWrites()) {
        throw std::runtime_error("Raster preparation incomplete. Could not save all requested tiles to " +
                                 (sources.cacheDirectory / rasterTileCacheDirectory).string());
    }
    progress(completed, total);
    if (failures != 0) {
        std::string message = std::to_string(failures) + " chart source(s) could not be prepared";
        for (const auto& error : errors) {
            message += "\n" + error;
        }
        throw std::runtime_error(message);
    }
}

} // namespace chart
