/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/charts.hpp"
#include "charts/supporting_text.hpp"
#include "charts/cache.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "charts/openseamap_ingestion.hpp"
#include "core/raster.hpp"
#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/http_fetch.hpp"
#include "downloader/openseamap_catalog.hpp"
#include "enc/catalogue.hpp"
#include "enc/s57_slices.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "enc/openseamap.hpp"
#include "enc/portrayal_sqlite.hpp"
#include "noaa/noaa_cell.hpp"
#include "portrayal/area_geometry_cache.hpp"
#include "raster/raster_generation.hpp"
#include "raster/raster_tile_cache.hpp"
#include "relief/relief_loader.hpp"
#include "scheduler/job_window.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/cache_file.hpp"
#include "util/cache_lock.hpp"

#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif

#include <openssl/evp.h>
#include <cpl_error.h>
#include <cpl_string.h>
#include <cpl_vsi.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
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
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t preparationWorkspaceBytes = 8 * 1024 * 1024;
constexpr std::size_t wholeCellDecoderOverhead = 4 * 1024 * 1024;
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
        if (::mkdtemp(pattern.data()) == nullptr) {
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
    std::error_code error;
    const auto source = fs::canonical(path, error);
    std::ifstream version((error ? path : source).string() + ".version");
    std::array<char, 4096> installed{};
    return version.getline(installed.data(), installed.size()) ? std::string(installed.data()) : std::string{};
}

bool advertisedPackageVersion(const fs::path& path, const ProviderCell& source) {
    const auto installed = cachedPackageVersion(path);
    return !installed.empty() && installed == source.packageVersion;
}

void writePackageVersion(const fs::path& path, const ProviderCell& cell) {
    const auto handle = std::span(reinterpret_cast<const std::uint8_t*>(cell.packageVersion.data()),
                                  cell.packageVersion.size());
    publishFile(path.string() + ".version", {handle});
}

void publishOpenSeaMapAlias(const fs::path& source, const fs::path& alias, std::stop_token stop) {
    const TemporaryDirectory staging(alias.parent_path());
    const auto link = staging.path() / alias.filename();
    fs::create_symlink(source.lexically_relative(alias.parent_path()), link);
    checkStop(stop);
    fs::rename(link, alias);
}

void commitOpenSeaMapDownload(const fs::path& staged, const fs::path& saved, const ProviderCell& provider,
                             const fs::path& cache, std::stop_token stop) {
    const auto immutable = saved.parent_path() / ".downloads" / provider.packageId;
    fs::create_directories(immutable);
    std::error_code error;
    const auto previous = fs::canonical(saved, error);
    const TemporaryDirectory staging(immutable);
    const auto source = staging.path() / saved.filename();
    fs::rename(staged, source);
    if (fs::is_regular_file(httpValidatorFile(staged))) {
        fs::rename(httpValidatorFile(staged), httpValidatorFile(source));
    }
    writeOpenSeaMapPackageMetadata(source, provider);
    writePackageVersion(source, provider);
    std::vector<fs::path> files;
    for (const auto& file : fs::directory_iterator(staging.path())) files.push_back(file.path());
    syncGenerationArtifacts(files, cache);

    const auto suffix = staging.path().filename().string().substr(std::string_view(".staging-").size());
    const auto version = immutable / ("download-" + suffix);
    const auto published = version / saved.filename();
    fs::rename(staging.path(), version);
    try {
        syncGenerationArtifact(published, cache);
        publishOpenSeaMapAlias(published, saved, stop);
    } catch (...) {
        fs::remove_all(version, error);
        throw;
    }
    // Flush the directory with the new alias before removing its predecessor.
    syncGenerationArtifact(published, cache);
    if (previous.parent_path().parent_path() == fs::canonical(immutable)) fs::remove_all(previous.parent_path(), error);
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

std::uint64_t openSeaMapTransferLimit(const fs::path& incoming, const std::string& url,
                                     std::uint64_t maximum, std::uint64_t budget, std::stop_token stop,
                                     bool conditional) {
    auto partial = incoming;
    partial += ".part";
    std::error_code error;
    const auto resume = fs::is_regular_file(partial, error) ? fs::file_size(partial) : 0;
    std::uint64_t occupied{};
    for (const auto& entry : fs::directory_iterator(incoming.parent_path())) {
        checkStop(stop);
        const auto file = entry.path();
        const auto suffix = file.extension();
        if (entry.is_regular_file() && file != partial &&
            (suffix == ".pbf" || suffix == ".osm" || suffix == ".zip" || suffix == ".part")) {
            const auto bytes = entry.file_size();
            occupied += std::min(bytes, budget - occupied);
        }
    }
    const auto available = fs::space(incoming.parent_path()).available;
    const auto retained = std::min(resume, maximum);
    const auto limit = std::min(budget - occupied, retained + std::min(available, maximum - retained));
    // A conditional GET may succeed without a response body. Leave that
    // decision to the server and apply the disk limit to any bytes it sends.
    if (conditional) return limit;
    std::uint64_t size{};
    try {
        size = httpsFileSize(url, stop);
    } catch (const std::exception&) {
        checkStop(stop);
        // A publisher can omit or reject HEAD. The transfer still enforces the byte limit.
    }
    if (limit <= resume || size > limit) {
        throw ResourcePressure("OpenSeaMap package requires " + (size == 0 ? std::string("more space") :
            std::to_string(size) + " bytes") + ", with a " + std::to_string(limit) + " byte cache/transfer limit");
    }
    if (size) std::osyncstream(std::clog) << "OpenSeaMap source " << incoming.filename().string()
        << " requires " << size << " bytes\n";
    return size ? size : limit;
}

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
                  CellCancellation* skip = nullptr)
        : sources_(sources), directory_(sources.cacheDirectory / "noaa"), cells_(cells), preparation_(preparation), skip_(skip),
          parentStop_(stop, [this] { cancellation_.request_stop(); }),
          policy_(sources.cellRefresh), refresh_(sources.refresh), offline_(sources.offline),
          resources_(sources.resources), priority_(priority), order_(cells.size()) {
        std::iota(order_.begin(), order_.end(), std::size_t{0});
        fs::create_directories(directory_);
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
        const auto count = std::min<std::size_t>(std::max(1u, sources.downloadJobs),
                                                std::max<std::size_t>(1, cells.size() - localCount_));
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
            const auto* provider = remoteProviderCell(sources_, cell);
            if ((skip_ && skip_->cancelled(cell)) || (provider && provider->installedOnly())) {
                // No transfer is needed for a cancelled request or an imported raster.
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
            try {
                checkStop(cellToken);
                fs::create_directories(saved.parent_path());
                sourceLock = std::make_shared<CacheLock>(saved.string() + ".lock", cellToken);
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
                const bool refreshDue = existed && (replace || (sources_.refreshCachedCells &&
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
                    const OriginTransfer origin(provider->packageUrl, descriptor.perOrigin, cellToken);
                    const auto incoming = saved.parent_path() /
                        (provider->packageId + ".incoming" + saved.extension().string());
                    const bool openSeaMap = descriptor.profile == ProductProfile::communityOsm;
                    auto current = existed && !replace && !newPackage ? saved : fs::path{};
                    if (openSeaMap && !current.empty()) current = fs::canonical(current);
                    std::optional<CacheLock> sourceBudgetLock;
                    std::optional<ResourceReservation> sourceDisk;
                    auto limit = descriptor.transferLimit;
                    if (openSeaMap) {
                        sourceBudgetLock.emplace(saved.parent_path() / ".source-transfers.lock", cellToken);
                        const auto budget = resources_ ? resources_->snapshot().budget.diskBytes : limit;
                        const bool conditional = !current.empty() && !readHttpValidator(httpValidatorFile(current)).empty();
                        limit = openSeaMapTransferLimit(incoming, provider->packageUrl, limit, budget, cellToken, conditional);
                        if (resources_ && limit != 0) {
                            sourceDisk = resources_->reserve(ResourceKind::disk, limit, cellToken, priority_);
                            if (!sourceDisk) throw ResourcePressure("OpenSeaMap source download disk budget is exhausted");
                        }
                    }
                    const PackageTransfer transferring(skip_, cell);
                    const auto downloaded = downloadChartPackage(provider->packageUrl, incoming, limit,
                        [&](const fs::path& path) {
                            if (openSeaMap) {
                                if (provider->packageId == openSeaMapMarineWaterPackage) {
                                    validateOpenSeaMapMarineWater(path, cellToken);
                                } else {
                                    validateOpenSeaMapPbf(path, cellToken);
                                }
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
                        }, cellToken, current, openSeaMap ? 1800 : 300);
                    changedPackage = downloaded != current;
                    if (openSeaMap) {
                        if (changedPackage) commitOpenSeaMapDownload(downloaded, saved, *provider, sources_.cacheDirectory, cellToken);
                    } else {
                        commitChartDownload(downloaded, saved);
                        writePackageVersion(saved, *provider);
                    }
                    noteRefresh(saved);
                } else if (!provider && refreshDue) {
                    const OriginTransfer origin("https://www.charts.noaa.gov", chartProvider(ChartProvider::noaa).perOrigin, cellToken);
                    result.checked = true;
                    result.staged = std::make_shared<StagedNoaaCell>(directory_, cell, sourceLock, cellToken, !replace);
                } else if (!provider) {
                    // Keep the first validated download if movement cancels preparation.
                    result.checked = !existed;
                    if (!existed) {
                        const OriginTransfer origin("https://www.charts.noaa.gov",
                                                    chartProvider(ChartProvider::noaa).perOrigin, cellToken);
                        downloadNoaaCell(cell, directory_, false, cellToken);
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
                const bool cancelled = cellToken.stop_requested();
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
        const auto read = [&](std::optional<Bounds> region) {
            return readCache(file, resources, stop, {.region = region, .residentLimit = request.residentLimit,
                .metadataOnly = request.metadataOnly, .verifyFrames = request.verifyFrames, .preparation = preparation});
        };
        auto chart = [&] {
            if (request.metadataOnly || !request.viewport) return read(std::nullopt);
            const auto& view = *request.viewport;
            try {
                return read(view.preferred);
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

std::string hashSources(const std::vector<fs::path>& paths, std::stop_token stop, std::string_view context) {
    using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Digest digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Could not initialize the chart source hash");
    }
    auto update = [&](const void* data, std::size_t size) {
        if (EVP_DigestUpdate(digest.get(), data, size) != 1) {
            throw std::runtime_error("Could not hash chart source");
        }
    };
    if (!context.empty()) {
        update(context.data(), context.size());
    }
    std::array<char, 64 * 1024> buffer{};
    for (const auto& path : paths) {
        checkStop(stop);
        const std::string name = path.filename().string();
        const std::string length = std::to_string(fs::file_size(path));
        update(name.c_str(), name.size() + 1);
        update(length.c_str(), length.size() + 1);

        std::ifstream input(path, std::ios::binary);
        if (!input) {
            throw std::runtime_error("Cannot read chart source " + path.string());
        }
        while (input.read(buffer.data(), buffer.size()) || input.gcount() != 0) {
            checkStop(stop);
            update(buffer.data(), static_cast<std::size_t>(input.gcount()));
        }
        if (!input.eof() || input.bad()) {
            throw std::runtime_error("Cannot hash chart source " + path.string());
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned length{};
    if (EVP_DigestFinal_ex(digest.get(), bytes.data(), &length) != 1) {
        throw std::runtime_error("Could not finish the chart source hash");
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string key;
    key.reserve(static_cast<std::size_t>(length) * 2);
    for (unsigned i = 0; i < length; ++i) {
        key += hex[bytes[i] >> 4U];
        key += hex[bytes[i] & 15U];
    }
    return key;
}

// Identity of the inputs as the file system reports it. Equal identities mean
// the files were not rewritten, so their stored digest still applies. The
// change time catches rewrites that restore the modification time; a rename
// also updates it, which costs one extra hash after a download is committed.
std::optional<std::string> sourceIdentity(const std::vector<fs::path>& paths, std::string_view context) {
    std::string identity = "sources-v2\n";
    identity += context;
    const auto nanoseconds = [](const timespec& time) {
        return static_cast<unsigned long long>(static_cast<long long>(time.tv_sec) * 1'000'000'000LL + time.tv_nsec);
    };
    for (const auto& path : paths) {
        struct stat info {};
        if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return std::nullopt;
        identity += '\n';
        identity += path.filename().string();
        identity += '\0';
        for (const auto value : {static_cast<unsigned long long>(info.st_dev),
                                 static_cast<unsigned long long>(info.st_ino),
                                 static_cast<unsigned long long>(info.st_size),
                                 nanoseconds(info.st_mtim), nanoseconds(info.st_ctim)}) {
            identity += ' ';
            identity += std::to_string(value);
        }
    }
    return identity;
}

bool hexDigest(std::string_view text) {
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

struct RememberedDigests {
    std::mutex mutex;
    std::unordered_map<std::string, std::string> digests;
};

RememberedDigests& rememberedDigests() {
    static RememberedDigests remembered;
    return remembered;
}

fs::path storedDigest(const fs::path& cacheDirectory, const std::string& identity) {
    return cacheDirectory / "fingerprints" / hashSources({}, {}, identity);
}

void rememberDigest(const std::string& identity, const std::string& digest, const fs::path& cacheDirectory) {
    {
        auto& remembered = rememberedDigests();
        const std::scoped_lock lock(remembered.mutex);
        remembered.digests.insert_or_assign(identity, digest);
    }
    if (cacheDirectory.empty()) return;
    const auto line = digest + '\n';
    try {
        publishFile(storedDigest(cacheDirectory, identity),
                    {std::span(reinterpret_cast<const std::uint8_t*>(line.data()), line.size())});
    } catch (const std::exception&) {
    }
}

// Digests are kept in memory and in the cache, keyed by the files' identity,
// so unchanged sources are hashed once.
std::string fingerprint(const std::vector<fs::path>& paths, std::stop_token stop, std::string_view context = {},
                        const fs::path& cacheDirectory = {}) {
    if (paths.empty()) return hashSources(paths, stop, context);
    const auto identity = sourceIdentity(paths, context);
    if (!identity) return hashSources(paths, stop, context);

    {
        auto& remembered = rememberedDigests();
        const std::scoped_lock lock(remembered.mutex);
        if (const auto found = remembered.digests.find(*identity); found != remembered.digests.end()) {
            return found->second;
        }
    }
    if (!cacheDirectory.empty()) {
        const auto stored = storedDigest(cacheDirectory, *identity);
        std::ifstream input(stored);
        std::string digest;
        if (input >> digest && hexDigest(digest)) {
            markCacheEntryUsed(stored);
            auto& remembered = rememberedDigests();
            const std::scoped_lock lock(remembered.mutex);
            remembered.digests.insert_or_assign(*identity, digest);
            return digest;
        }
    }
    auto digest = hashSources(paths, stop, context);
    // Remember the digest only if the files did not change while being read.
    if (sourceIdentity(paths, context) == identity) rememberDigest(*identity, digest, cacheDirectory);
    return digest;
}

void renamedSource(const fs::path& from, const fs::path& to, const std::string& digest,
                   const fs::path& cacheDirectory) {
    if (from.filename() != to.filename()) return;
    if (const auto identity = sourceIdentity({to}, {})) rememberDigest(*identity, digest, cacheDirectory);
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
    return hashSources({}, stop, key.str());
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
        if (VSIStatL(path.c_str(), &info) == 0 && info.st_size > 0) {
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
          rasterCache_(cacheDirectory_, resources_.get()), vectorPortrayal_(std::move(portrayal)) {
        checkStop(stop);
    }

    bool vectorReady() const { return static_cast<bool>(vector_); }
    const std::shared_ptr<const VectorPortrayal>& vectorPortrayal() const { return vectorPortrayal_; }

    void prepareVector(const ChartSources& sources, std::stop_token stop, bool parallelIndexReads) {
        checkStop(stop);
        auto vector = std::make_unique<VectorResources>();
#ifdef BBN_HAS_FEATURE_DATABASE
        vector->featureDatabase = sources.featureDatabase.empty() ? cacheDirectory_ / "features.sqlite" :
            fs::absolute(sources.featureDatabase).lexically_normal();
        vector->featureStore.emplace(vector->featureDatabase, FeatureStore::Mode::readWrite,
                                     FeatureStore::Options{.resources = resources_});
        vector->featureDatabase = fs::canonical(vector->featureDatabase);
        vector->featureStore->bindInventory(cacheDirectory_ / "chart-inventory.sqlite");
#else
        static_cast<void>(parallelIndexReads);
        if (!sources.featureDatabase.empty()) {
            throw std::runtime_error("This build has no SQLite chart feature database support");
        }
#endif
        if (!vectorPortrayal_) prepareVectorPortrayal(sources, stop);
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
    void prepareVectorPortrayal(const ChartSources& sources, std::stop_token stop) {
        auto portrayal = std::make_shared<VectorPortrayal>();
        try {
            portrayal->catalogue.emplace(sources.cacheDirectory, sources.catalogue, sources.offline,
                                         sources.portrayal.palette, stop);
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
        if (needsVector && (meshes_.empty() || portrayal_ != sources.portrayal)) {
            meshes_ = meshDirectory(sources.portrayal, stop);
            portrayal_ = sources.portrayal;
        }
        portrayalRevision_ = sources.portrayalRevision;
    }

    std::uint64_t portrayalRevision() const { return portrayalRevision_; }
    fs::path meshesFor(const fs::path& base, std::stop_token stop) const {
        if (!portrayal_.safety_depth && !portrayal_.safety_contour && !portrayal_.two_shades) return meshes_;
        const auto equivalent = implicitSafetyDefaults(settingsFor({}, base));
        return equivalent == portrayal_ ? meshes_ : meshDirectory(equivalent, stop);
    }

    fs::path openSeaMapMeshes(std::stop_token stop) const {
        auto options = portrayal_;
        options.safety_depth.reset();
        options.safety_contour.reset();
        options.shallow_contour.reset();
        options.deep_contour.reset();
        options.two_shades.reset();
        return meshDirectory(options, stop);
    }

    std::vector<fs::path> previousDefaultMeshDirectories(const fs::path& base, std::stop_token stop) const {
        const auto defaults = settingsFor({}, base);
        const auto canonical = implicitSafetyDefaults(defaults);
        std::vector<NativePortrayalOptions> options{canonical};
        const auto addExplicitDefault = [&](auto member, auto value) {
            if ((canonical.*member).has_value()) return;
            const auto implicitCount = options.size();
            for (std::size_t i = 0; i < implicitCount; ++i) {
                auto variant = options[i];
                variant.*member = value;
                options.push_back(std::move(variant));
            }
        };
        addExplicitDefault(&NativePortrayalOptions::safety_depth, defaults.safety_depth);
        addExplicitDefault(&NativePortrayalOptions::safety_contour, defaults.safety_contour);
        addExplicitDefault(&NativePortrayalOptions::two_shades, defaults.two_shades);

        std::vector<fs::path> variants;
        variants.reserve(options.size() - 1);
        for (const auto& variant : std::span(options).subspan(1)) {
            if (variant == portrayal_) variants.insert(variants.begin(), meshes_);
            else variants.push_back(meshDirectory(variant, stop));
        }
        return variants;
    }

    const fs::path& cacheDirectory() const { return cacheDirectory_; }
    const fs::path& featureDatabase() const { return vector_->featureDatabase; }
    const ResourceManager* resources() const { return resources_.get(); }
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
        auto work = resources_->reserve(ResourceKind::preparation, bytes, stop,
                                        currentJobPriority(), std::chrono::milliseconds(350));
        checkStop(stop);
        if (!work) throw ChartMemoryLimit(source.filename().string());
        return std::move(*work);
    }

    void retain(Chart& chart, const ChartMeshRequest& request) const {
        auto bytes = residentBytes(chart);
        if (bytes > request.residentLimit) throw ChartMemoryLimit(chart.id());
        if (!resources_) return;
        if (chart.rasterPage) {
            for (const auto& tile : chart.rasterPage->tiles) {
                if (tile->memory) {
                    bytes -= std::min(tile->memory->bytes(), sizeof(ChartRasterTile) + tile->raster.rgba.capacity());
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
    }

    Chart compileToCache(const fs::path& path, const ChartRecordSource& dataset, const fs::path& workspace,
                         const fs::path& mesh, const fs::path& areaPath, bool indexedRecords, std::stop_token stop) const {
        checkStop(stop);
        const bool community = dataset.metadata.standard == EncStandard::openSeaMap;
        const bool safetyProfile = !community && indexedRecords && (portrayal_.safety_depth ||
                                   portrayal_.safety_contour || portrayal_.shallow_contour ||
                                   portrayal_.deep_contour || portrayal_.two_shades);
        std::osyncstream(std::cerr) << (community ? "Preparing OpenSeaMap mesh for " : safetyProfile ?
                                      "Preparing safety portrayal for " : "Preprocessing ")
                                    << path.filename().string() << '\n';
        const auto& catalogue = vectorPortrayal_->catalogue;
        if (!catalogue && dataset.metadata.standard != EncStandard::s57) {
            throw std::runtime_error(std::string(chartStandardName(dataset.metadata.standard)) +
                                     " charts require the IHO portrayal catalogue");
        }
        const auto settings = settingsFor(portrayal_, path);
        const auto compile = [&](const fs::path& staging, AreaGeometryCache* geometry) {
            ChartCacheWriter writer(mesh, stop, resources_.get());
            const auto emit = [&](const Tile& tile) { writer.append(tile); };
            auto result = catalogue
                ? catalogue->compileStreamed(path, settings, stop, portrayal_, dataset, staging, emit, geometry)
                : compileEnc(path, dataset, emit, staging, stop, settings);
            if (geometry) geometry->commit();
            writer.finish(result);
            return result;
        };
        if (!catalogue) return compile(workspace, nullptr);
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

    fs::path meshDirectory(const NativePortrayalOptions& portrayal, std::stop_token stop) const {
        const auto& catalogue = vectorPortrayal_->catalogue;
        auto configuration = catalogue ? portrayalKey(portrayal, catalogue->layoutDigest(), stop) : "basic";
        if (!catalogue && portrayal != NativePortrayalOptions{}) {
            configuration += '-' + portrayalKey(portrayal, {}, stop);
        }
        return cacheDirectory_ / "meshes" / CHART_CACHE_VERSION / configuration;
    }

    WorkerPool& workers_;
    NativePortrayalOptions portrayal_;
    fs::path cacheDirectory_;
    std::shared_ptr<ResourceManager> resources_;
    mutable InventoryStore inventory_;
    mutable RasterTileCache rasterCache_;
    std::shared_ptr<const VectorPortrayal> vectorPortrayal_;
    std::unique_ptr<VectorResources> vector_;
    fs::path meshes_;
    std::uint64_t portrayalRevision_{};
};

struct ChartIndex {
    const ChartCompiler& compiler;
    std::string source;
    std::string member;
    const std::string& fingerprint;

    [[nodiscard]] bool needed() const {
#ifdef BBN_HAS_FEATURE_DATABASE
        const auto* store = compiler.featureReader();
        return store && !store->containsManaged({source, member, fingerprint});
#else
        return false;
#endif
    }

    [[nodiscard]] bool write(const ChartRecordSource& dataset, std::stop_token stop) const {
#ifdef BBN_HAS_FEATURE_DATABASE
        return compiler.featureStore()->stage({source, member, fingerprint}, dataset, stop) ==
            FeatureStore::StageResult::written;
#else
        static_cast<void>(dataset);
        static_cast<void>(stop);
        return false;
#endif
    }

    std::optional<ChartRecordSource> read(std::stop_token stop) const {
#ifdef BBN_HAS_FEATURE_DATABASE
        return compiler.featureReader()->records({source, member, fingerprint}, stop, 512);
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
    revision.standard = chartStandardName(metadata.standard);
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
    if (metadata.standard == EncStandard::openSeaMap) {
        // Geographic envelopes are selection hints. They never become water
        // geometry or authoritative navigational coverage.
        revision.qualitySummary = "OpenStreetMap community data | no authoritative depth coverage";
        if (const auto* timestamp = featureAttribute(metadata.sourceAttributes, "sourceTimestamp")) {
            revision.updateDate = attributeText(*timestamp);
        }
        std::map<std::pair<int, int>, Bounds> occupied;
        dataset.replayKind(RecordKind::feature, [&](const ChartFeature& record, std::size_t) {
            if (!record.bounds) return;
            const auto& box = *record.bounds;
            for (auto x = static_cast<int>(std::floor(box.minX)); x <= std::floor(box.maxX); ++x) {
                for (auto y = static_cast<int>(std::floor(box.minY)); y <= std::floor(box.maxY); ++y) {
                    occupied[{x, y}].merge({std::max(box.minX, double(x)), std::max(box.minY, double(y)),
                                            std::min(box.maxX, x + 1.0), std::min(box.maxY, y + 1.0)});
                }
            }
        });
        for (const auto& [tile, envelope] : occupied) {
            auto bounds = envelope;
            constexpr double minimumSpan = 0.000001;
            if (bounds.west == bounds.east) { bounds.west -= minimumSpan; bounds.east += minimumSpan; }
            if (bounds.south == bounds.north) { bounds.south -= minimumSpan; bounds.north += minimumSpan; }
            coverage(bounds, {}, false);
        }
        return revision;
    }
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

void writeGenerationManifest(const fs::path& path, const DatasetGeneration& generation, const fs::path& source,
                             const fs::path& mesh, std::string_view member, const fs::path& cacheRoot) {
    std::ostringstream manifest;
    manifest << "BBN-GENERATION-1\n" << generation.version().fingerprint << '\n'
             << std::quoted(source.lexically_relative(generation.bundle()).generic_string()) << '\n'
             << std::quoted(mesh.lexically_relative(generation.bundle()).generic_string()) << '\n'
             << std::quoted(std::string(member)) << '\n';
    const auto bytes = std::move(manifest).str();
    publishFile(path, {std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size())}, true);
    syncGenerationArtifacts(std::array{mesh, path}, cacheRoot);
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

fs::path stageGenerationInputs(const ChartCompiler& compiler, const DatasetGeneration& generation,
                               const fs::path& input, std::span<const fs::path> files, std::stop_token stop,
                               std::string_view context = {}) {
    const auto directory = generation.bundle() / "source";
    const auto path = directory / input.filename();
    if (fs::is_regular_file(path)) return path;
    fs::create_directories(generation.bundle());
    const CacheLock lock(generation.bundle() / ".source.lock", stop);
    if (fs::is_regular_file(path)) return path;

    const TemporaryDirectory temporary(generation.bundle());
    std::vector<fs::path> staged;
    for (const auto& file : files) {
        auto& output = staged.emplace_back(temporary.path() / file.filename());
        std::error_code linkError;
        if (!context.empty()) fs::create_hard_link(file, output, linkError);
        if (context.empty() || linkError) copyGenerationInput(file, output, stop);
    }
    if (fingerprint(staged, stop, context) != generation.version().fingerprint ||
        !fs::is_regular_file(temporary.path() / input.filename())) {
        throw std::runtime_error("Chart source changed while copying " + input.string());
    }
    syncGenerationArtifacts(staged, compiler.cacheDirectory());
    fs::rename(temporary.path(), directory);
    syncGenerationArtifact(path, compiler.cacheDirectory());
    return path;
}

std::vector<fs::path> generationInputs(const fs::path& source, ChartProvider provider,
                                      std::optional<std::size_t> archiveIndex, const std::string& key) {
    return provider == ChartProvider::openseamap ? openSeaMapInputs(source) : encSourceFiles({source, archiveIndex, key});
}

std::optional<unsigned> updateNumber(std::string_view text) {
    if (text.empty()) return {};
    unsigned value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return {};
    return value;
}

std::vector<unsigned> updateFiles(const fs::path& base) {
    const std::unique_ptr<char*, decltype(&CSLDestroy)> names(VSIReadDir(base.parent_path().c_str()), CSLDestroy);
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
                                        std::size_t decoderBytes, bool wholeCellFits) {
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
    auto dataset = wholeCellFits ? spoolChartDataset(base, workspace, stop)
                                 : spoolS57ChartDataset(base, workspace, decoderBytes - s57SpoolOverhead, stop);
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
        const VsiFile input(VSIFOpenL(source.c_str(), "rb"), VSIFCloseL);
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

std::optional<Chart> prepareGeneration(const ChartCompiler& compiler, ChartProvider provider, std::string identity,
                                      const fs::path& origin, const fs::path& input, std::string member,
                                      std::optional<std::size_t> archiveIndex, std::string key,
                                      const std::optional<InventoryRevision>& installed, std::stop_token stop,
                                      const ChartMeshRequest& request, bool warmOnly = false, bool preserveActive = false,
                                      const ProviderCell* advertised = nullptr) {
    // NOAA's stable cell ID is its inventory identity, while ZIP member paths
    // stay private to the source manifest.
    const InventoryGenerationKey lifecycle{"installed", identity, key};
    const bool community = provider == ChartProvider::openseamap;
    const auto inputContext = community ? openSeaMapFilterVersion : std::string_view{};
    const auto needsPublication = !installed || installed->cell.fingerprint != key ||
                                  installed->generationManifest.empty();
    const auto meshRoot = compiler.cacheDirectory() / "meshes";
    const auto baseName = member.empty() ? input.filename() : fs::path(member).filename();
    const auto meshes = community ? compiler.openSeaMapMeshes(stop) : compiler.meshesFor(baseName, stop);
    const auto configuration = meshes.lexically_relative(meshRoot);
    const auto configName = configuration.generic_string();
    const auto observe = [&](InventoryObservation state) { observeLifecycle(compiler.inventory(), lifecycle, state); };
    bool publishing = needsPublication && !preserveActive;
    bool ingesting = false;
    bool portraying = false;
    try {
        const auto featureMember = provider == ChartProvider::noaa ? std::string{} : member;
        auto generation = std::make_shared<DatasetGeneration>(compiler.cacheDirectory(),
            DatasetVersionRef{origin.string(), featureMember, key}, compiler.featureDatabase(), stop);
        if (publishing) observe({ActivationState::staged});
        auto files = generationInputs(input, provider, archiveIndex, key);
        if (files.empty()) throw std::runtime_error("Missing chart inputs for " + origin.string());
        if (community && compiler.featureDatabase().empty()) {
            throw std::runtime_error("OpenSeaMap preparation requires the chart feature database");
        }
        const auto source = stageGenerationInputs(compiler, *generation, input, files, stop, inputContext);
        if (publishing) observe({SourceAvailability::local});
        const auto base = member.empty() ? source : fs::path("/vsizip/{" + source.string() + '}') / member;
        const auto prepared = generation->bundle() / "prepared" / configuration;
        const auto selector = fingerprint({}, stop, member);
        // Polygon triangulation depends on normalized geometry and the cell
        // projection, independently of the active portrayal catalogue and safety profile.
        const auto areaGeometry = generation->bundle() / "geometry" / "enc-areas-1" / (selector + ".sqlite");
        const ChartIndex index{compiler, origin.string(), featureMember, key};
        const auto needsIndex = index.needed();
        const auto requiredMesh = prepared / (selector + ".mesh");
        auto mesh = requiredMesh;
        fs::create_directories(prepared);
        const CacheLock meshLock(requiredMesh.string() + ".lock", stop);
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
        if (!needsIndex && !needsPublication && !cached && !fs::exists(requiredMesh)) {
            const auto reuse = [&](const fs::path& variant) {
                if (fs::is_regular_file(variant)) {
                    const CacheLock variantLock(variant.string() + ".lock", stop);
                    cached = compiler.read(variant, stop, readRequest);
                    if (cached) mesh = variant;
                }
            };
            const auto legacyName = key + '-' + selector + ".mesh";
            reuse(meshes / legacyName);
            if (!cached) {
                // Older builds hashed explicit defaults as separate variants.
                // Look for just those equivalent settings without scanning the cache.
                for (const auto& variant : compiler.previousDefaultMeshDirectories(baseName, stop)) {
                    reuse(generation->bundle() / "prepared" / variant.lexically_relative(meshRoot) / requiredMesh.filename());
                    if (!cached) reuse(variant / legacyName);
                    if (cached) break;
                }
            }
        }
        if (warmOnly && !needsIndex && !needsPublication && cached) {
            if (community) std::osyncstream(std::clog) << identity << " | reused indexed generation and mesh\n";
            return std::nullopt;
        }
        ResourceReservation work;
        // The normalized spool is replayed during indexing and portrayal. Hold
        // its disk reservation until the dataset and its workspace are gone.
        std::optional<ResourceReservation> scratch;
        std::optional<TemporaryDirectory> workspace;
        std::optional<ChartRecordSource> dataset;
        bool indexedRecords = false;
        if (!cached || needsPublication) {
            // Mesh pick IDs refer to the record order of the exact managed generation.
            if (!needsIndex) dataset = index.read(stop);
            indexedRecords = dataset.has_value();
            const auto updates = community ? std::vector<unsigned>{} : updateFiles(base);
            const auto rawBytes = community && !dataset ? fs::file_size(base) : 0;
            const auto estimate = community ? (32U << 20) + 6 * std::min<std::uintmax_t>(rawBytes, 20U << 20) :
                                               driverPreparationBytes(base, updates, stop);
            const auto workspaceBytes = std::min(preparationWorkspaceBytes, estimate);
            const bool s101 = !community && !dataset && isS101Cell(base);
            const auto decoderBytes = dataset ? 0 : compiler.decoderBudget(estimate, s101);
            work = compiler.reservePreparation(base, std::max(workspaceBytes, decoderBytes), stop);
            if (ingesting) observe({IngestionState::running});
            workspace.emplace(generation->bundle());
            if (!dataset && community) {
                const auto limit = compiler.resources() ? compiler.resources()->snapshot().budget.diskBytes :
                                                          std::numeric_limits<std::size_t>::max();
                const auto available = std::min<std::uintmax_t>(fs::space(workspace->path()).available, limit);
                // Compressed PBF node and way data can expand substantially in GDAL's SQLite index.
                const auto expansion = base.extension() == ".pbf" ? 16U : 6U;
                const auto overhead = std::min<std::uintmax_t>(24U << 20, available);
                const auto scratchBytes = overhead + expansion * std::min(rawBytes, (available - overhead) / expansion);
                if (scratchBytes < (8U << 20)) throw ResourcePressure("Insufficient temporary disk for OpenSeaMap ingestion");
                scratch = compiler.resources() ? compiler.resources()->tryReserve(ResourceKind::disk, scratchBytes)
                                               : std::optional<ResourceReservation>{ResourceReservation{}};
                if (!scratch) throw ResourcePressure("Cannot reserve temporary disk for OpenSeaMap ingestion");
                dataset = readOpenSeaMapRecords(base, identity.substr(identity.find(':') + 1), workspace->path(),
                                               decoderBytes, scratchBytes, stop);
                // GDAL and shoreline staging are gone. Charge the retained files
                // so mesh staging can use the released disk reservation.
                std::uintmax_t retainedBytes{};
                for (const auto& file : fs::directory_iterator(workspace->path())) {
                    if (file.is_regular_file()) retainedBytes += file.file_size();
                }
                scratch->shrink(retainedBytes);
                work.shrink(workspaceBytes);
            } else if (!dataset) {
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
                try {
                    dataset = readGenerationDataset(base, updates, workspace->path(), stop, s101, decoderBytes,
                                                    wholeCellFits);
                } catch (const ResourcePressure&) {
                    throw;
                } catch (const std::exception&) {
                    checkStop(stop);
                    if (updates.empty() || updates.front() == 1 || s101) throw;
                    const TemporaryDirectory driverStaging(workspace->path());
                    const auto driverPath = reissuedDriverPath(base, updates, driverStaging.path(), stop);
                    dataset = readGenerationDataset(driverPath, updates, workspace->path(), stop, false, decoderBytes,
                                                    wholeCellFits);
                }
                work.shrink(workspaceBytes);
            }
            if (advertised && !community) {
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
        std::optional<ResourceReservation> writeWorkspace;
        if ((needsIndex || needsPublication) && !generation->featureDatabase().empty()) {
            const auto database = generation->featureDatabase().string();
            const auto ledger = generation->bundle() / "feature-stores" / fingerprint({}, stop, database);
            if (!fs::is_regular_file(ledger)) {
                publishFile(ledger, {std::span(reinterpret_cast<const std::uint8_t*>(database.data()), database.size())}, true);
            }
            // A retried publication can reuse files whose previous sync did not finish.
            syncGenerationArtifact(ledger, compiler.cacheDirectory());
            // SQLite commits the staged index with WAL and synchronous=FULL.
            // Opening and closing the database directly would release process locks.
            if (needsIndex && warmOnly && request.verifyFrames && compiler.workers().size() > 1) {
                if (compiler.resources()) {
                    writeWorkspace = compiler.resources()->tryReserve(ResourceKind::preparation, preparationWorkspaceBytes);
                } else {
                    writeWorkspace.emplace();
                }
            }
            if (needsIndex && !writeWorkspace && !index.write(*dataset, stop)) {
                // A concurrent preparation or an adopted legacy version may
                // already have assigned ordinals. Use that version's order.
                dataset = index.read(stop);
                if (!dataset) throw std::runtime_error("Cannot replay the indexed ENC generation for " + origin.string());
            }
            if (!writeWorkspace) {
                observe({IngestionState::indexed});
                if (community && needsIndex) std::osyncstream(std::clog) << identity << " | feature index staged\n";
                ingesting = false;
            }
        }
        if (!cached) {
            observe({PortrayalState::queued, configName});
            observe({PortrayalState::preparing, configName});
            portraying = true;
        }
        Chart result;
        if (writeWorkspace) {
            const TemporaryDirectory staging(workspace->path());
            const auto provisional = staging.path() / "unpublished.mesh";
            // Each spool replay opens its own cursor. An idle worker can
            // index this cell alongside portrayal. With a full pool, get()
            // below runs the deferred write on this worker instead.
            const auto parallelWrite = std::async(std::launch::deferred, [&] { return index.write(*dataset, stop); }).share();
            compiler.workers().tryPost(currentJobPriority(), [write = parallelWrite] { write.wait(); });
            std::exception_ptr portrayalFailure;
            try {
                result = compiler.compileToCache(base, *dataset, staging.path(), provisional, areaGeometry, indexedRecords, stop);
            } catch (...) {
                portrayalFailure = std::current_exception();
            }
            const bool wrote = parallelWrite.get();
            writeWorkspace.reset();
            observe({IngestionState::indexed});
            ingesting = false;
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
        try {
            compiler.inventory().recordPreparedPortrayal(lifecycle, configName,
                                                          mesh.lexically_relative(compiler.cacheDirectory()));
        } catch (const std::exception& failure) {
            std::osyncstream(std::cerr) << lifecycle.identity << " lifecycle: " << failure.what() << '\n';
        }
        portraying = false;
        const auto update = dataset ? updateNumber(dataset->metadata.update) : updateNumber(installed->cell.update);
        std::optional<InventoryRevision> revision;
        std::optional<portrayal_sqlite::Database> coverage;
        if (publishing) {
            coverage.emplace(workspace->path() / "inventory-coverage", stop,
                "CREATE TABLE part(west REAL,south REAL,east REAL,north REAL,wkb BLOB,excluded INTEGER); BEGIN;");
            auto* database = coverage->get();
            {
                portrayal_sqlite::Statement part(database, "INSERT INTO part VALUES(?,?,?,?,?,?)");
                revision.emplace(preparedRevision(provider, identity, input, featureMember, key, *dataset,
                    result, archiveIndex, [&](Bounds bounds, std::span<const std::uint8_t> wkb, bool exclusion) {
                        const auto [west, south, east, north] = bounds;
                        part.run(west, south, east, north, wkb, exclusion);
                    }));
            }
            portrayal_sqlite::execute(database, "COMMIT;");
            sqlite3_db_release_memory(database);
            revision->cell.source = origin;
            if (advertised) {
                revision->producer = advertised->producer;
                revision->standard = chartProvider(provider).product;
                revision->providerFingerprint = advertised->packageVersion;
            }
        }
        dataset.reset();
        if (!coverage) workspace.reset();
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
            if (provider != ChartProvider::local && provider != ChartProvider::noaa) {
                result.inventoryId = identity;
                result.sourcePackageVersion = advertised ? advertised->packageVersion :
                    installed ? installed->providerFingerprint : std::string{};
                result.usageBand = chartBandForScale(result.compilationScale);
            }
            compiler.display(result);
            compiler.retain(result, request);
        }
        checkStop(stop);
        if (revision) {
            if (fingerprint(generationInputs(input, provider, archiveIndex, key), stop, inputContext,
                            compiler.cacheDirectory()) != key) {
                throw std::runtime_error("Chart source changed during preprocessing: " + origin.string());
            }
            const auto manifest = prepared / (selector + ".manifest");
            writeGenerationManifest(manifest, *generation, source, mesh, member, compiler.cacheDirectory());
            revision->generationManifest = manifest.lexically_relative(compiler.cacheDirectory());
            observe({ActivationState::validated, {}, {}, revision->generationManifest});
            const CoveragePartSource replayCoverage = [&](const CoveragePartConsumer& consume) {
                portrayal_sqlite::Statement parts(coverage->get(),
                    "SELECT west,south,east,north,wkb,excluded FROM part ORDER BY rowid");
                while (parts.next()) {
                    checkStop(stop);
                    consume({parts.real(0), parts.real(1), parts.real(2), parts.real(3)}, parts.blob(4),
                            parts.integer(5) != 0);
                }
            };
            if (!compiler.inventory().activateGeneration(*revision, installed ? installed->publication : 0, stop,
                                                         replayCoverage)) {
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
    const DatasetGeneration pin(compiler.cacheDirectory(),
        {revision.cell.source.string(), revision.cell.member, revision.cell.fingerprint}, compiler.featureDatabase(), stop);
    const auto manifest = readGenerationManifest(compiler.cacheDirectory(), revision);
    return prepareGeneration(compiler, revision.cell.provider, revision.identity, revision.cell.source,
                             manifest.source, manifest.member, revision.cell.archiveIndex, revision.cell.fingerprint,
                             revision, stop, request, warmOnly, true);
}

std::optional<Chart> loadNoaa(const ChartSources& sources, const ChartCompiler& compiler, const std::string& cell,
                              std::stop_token stop, std::string& refreshFailure,
                              const StagedNoaaCell* staged = nullptr, bool warmOnly = false,
                              bool downloadedAlias = false) {
    const auto saved = compiler.cacheDirectory() / "noaa" / (cell + ".zip");
    std::optional<CacheLock> lock;
    if (!staged) lock.emplace(saved.string() + ".lock", stop);
    const auto installed = compiler.inventory().active("installed", cell, /*includeCoverage=*/false);
    const bool refresh = staged && fs::weakly_canonical(fs::absolute(staged->archive)) != saved;
    std::string key;
    if (!refresh && !downloadedAlias && installed && !installed->generationManifest.empty()) {
        // A download-only refresh can advance the raw archive independently
        // of the installed mesh. Check it during an explicit cache sweep.
        if (warmOnly && sources.meshRequest.verifyFrames && fs::is_regular_file(saved)) {
            key = fingerprint({saved}, stop, {}, compiler.cacheDirectory());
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
    if (key.empty()) key = fingerprint({input}, stop, {}, compiler.cacheDirectory());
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
    auto result = prepareGeneration(compiler, ChartProvider::noaa, cell, saved, input, member, {}, key,
                                    installed, stop, sources.meshRequest, warmOnly);
    if (refresh) {
        // The reusable download and its HTTP validators are a convenience
        // after commit. Offline reopening uses the durable manifest even if
        // the process stops during this housekeeping step.
        try {
            commitChartDownload(staged->archive, saved);
            renamedSource(staged->archive, saved, key, sources.cacheDirectory);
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

std::optional<Chart> loadProviderCell(const ChartSources& sources, const ChartCompiler& compiler,
                                      const ProviderCell& cell, std::stop_token stop, bool warmOnly,
                                      std::string& refreshFailure, bool useCachedArchive = false) {
    const auto saved = providerPackagePath(compiler.cacheDirectory(), cell);
    fs::create_directories(saved.parent_path());
    const CacheLock cellLock(saved.parent_path() / (cell.id() + ".cell.lock"), stop);
    const auto installed = compiler.inventory().active("installed", cell.id(), /*includeCoverage=*/false);
    if (!useCachedArchive && cell.installedOnly() && (!installed || installed->generationManifest.empty())) {
        throw std::runtime_error("No installed chart for " + cell.id());
    }
    std::error_code archiveError;
    const bool localGenerationOnly = !sources.refresh && !sources.refreshCachedCells &&
        !fs::is_regular_file(saved, archiveError);
    if (!useCachedArchive && installed && !installed->generationManifest.empty() &&
        (cell.installedOnly() || sources.offline || !refreshFailure.empty() || localGenerationOnly)) {
        return loadPublished(compiler, *installed, stop, sources.meshRequest, warmOnly);
    }
    std::optional<CacheLock> packageLock;
    try {
        packageLock.emplace(saved.string() + ".lock", stop, LOCK_SH);
        const bool community = cell.provider == ChartProvider::openseamap;
        std::optional<CacheLock> marineLock;
        if (community && cell.packageId.starts_with("geofabrik-")) {
            const auto marine = openseamapMarineWaterPath(compiler.cacheDirectory());
            marineLock.emplace(marine.string() + ".lock", stop, LOCK_SH);
        }
        const auto key = community ? fingerprint(openSeaMapInputs(saved), stop, openSeaMapFilterVersion,
                                                  compiler.cacheDirectory()) :
                                     fingerprint({saved}, stop, {}, compiler.cacheDirectory());
        auto available = cell;
        available.packageVersion = cachedPackageVersion(saved);
        const bool currentPackage = !available.packageVersion.empty() && available.packageVersion == cell.packageVersion;
        if (community) {
            auto result = prepareGeneration(compiler, cell.provider, cell.id(), saved, saved, {}, {}, key,
                                            installed, stop, sources.meshRequest, warmOnly, false, &available);
            if (currentPackage) observeLifecycle(compiler.inventory(), {"installed", cell.id(), key},
                                                {SourceFreshness::current});
            return result;
        }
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
        if (!warmOnly) std::osyncstream(std::clog) << cell.id() << " | " << cell.producer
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
    return lockDir / ("archive-" + fingerprint({}, stop, origin.generic_string()));
}

std::optional<Chart> loadLocalGeneration(const ChartCompiler& compiler, const fs::path& source,
                          const std::string& member, std::optional<std::size_t> archiveIndex,
                          std::string_view expectedFingerprint, std::stop_token stop, const ChartMeshRequest& request,
                          bool warmOnly = false) {
    const auto origin = fs::absolute(source).lexically_normal();
    const auto identity = inventoryKey(origin, member);
    const auto lockDir = localLockDirectory(compiler);
    std::optional<CacheLock> archiveLock;
    if (archiveIndex) archiveLock.emplace(localArchiveLock(lockDir, origin, stop), stop, LOCK_SH);
    const CacheLock lock(lockDir / fingerprint({}, stop, identity), stop);
    const auto installed = compiler.inventory().active("installed", identity, /*includeCoverage=*/false);
    try {
        const auto files = encSourceFiles({origin, archiveIndex});
        const auto key = fingerprint(files, stop, {}, compiler.cacheDirectory());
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
    auto result = std::move(*loadLocalGeneration(compiler, cell.source, cell.member, cell.archiveIndex,
                                                 cell.fingerprint, stop, request));
    result.inventoryId = cell.id();
    return result;
}

void streamLocalArchive(const fs::path& source, const ChartCompiler& compiler, WorkerPool& pool,
                        const std::function<void(Chart)>& onChart, std::stop_token stop, const ChartMeshRequest& request) {
    const auto origin = fs::absolute(source).lexically_normal();
    const auto key = fingerprint({origin}, stop, {}, compiler.cacheDirectory());
    const auto archive = fs::path("/vsizip/{" + origin.string() + '}');
    auto paths = listEncArchiveCells(origin, stop);
    for (auto& path : paths) path = path.lexically_relative(archive);
    bool complete = true;
    PreparationBatch batch(pool);
    batch.run(paths.size(), stop, [&](std::size_t index) {
        batch.post(index, Priority::visibleChart, [&, index] {
            return PreparationResult{.chart = loadLocalGeneration(compiler, origin, paths[index].native(),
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
    for (const auto& path : paths) members.insert(path.native());
    const CacheLock archiveLock(localArchiveLock(localLockDirectory(compiler), origin, stop), stop);
    if (fingerprint({origin}, stop, {}, compiler.cacheDirectory()) != key ||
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

fs::path stageReissuedEncForDriver(const fs::path& base, const fs::path& directory, std::stop_token stop) {
    const auto updates = updateFiles(base);
    if (updates.empty() || updates.front() == 1 || isS101Cell(base)) return {};
    fs::create_directories(directory);
    return reissuedDriverPath(base, updates, directory, stop);
}

std::string encSourcesFingerprint(const std::vector<fs::path>& paths, std::stop_token stop,
                                  std::string_view context, const fs::path& cacheDirectory) {
    return fingerprint(paths, stop, context, cacheDirectory);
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

bool noaaCatalogueForView(const ChartSources& sources, std::span<const ChartProvider> regionalProviders) {
    if (!sources.enableNoaa) return false;
    const bool remoteRegional = std::ranges::any_of(regionalProviders, [](ChartProvider provider) {
        return provider != ChartProvider::openseamap;
    });
    if (!sources.offline && (!sources.automaticRegionalProviders || !remoteRegional)) return true;
    std::error_code ignored;
    return fs::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored);
}

std::shared_ptr<const ProviderCatalogue> loadProviderCatalogues(const ChartSources& sources,
    std::span<const ChartProvider> providers, std::stop_token stop) {
    auto result = sources.providerCatalogue ? std::make_shared<ProviderCatalogue>(*sources.providerCatalogue)
                                            : std::make_shared<ProviderCatalogue>();
    for (const auto provider : providers) {
        if (stop.stop_requested()) return sources.providerCatalogue;
        const auto& descriptor = chartProvider(provider);
        try {
            const auto catalogue = openProviderCatalogue(provider, sources.cacheDirectory, sources.catalogueRefresh,
                                                         sources.offline, stop, sources.resources.get());
            if (stop.stop_requested()) return sources.providerCatalogue;
            std::erase_if(*result, [&](const auto& row) { return row.second.provider == provider; });
            result->insert(catalogue->begin(), catalogue->end());
        } catch (const std::exception& failure) {
            if (stop.stop_requested()) return sources.providerCatalogue;
            std::osyncstream(std::cerr) << descriptor.title << ": " << failure.what() << '\n';
        }
        if (sources.refreshStatus) {
            sources.refreshStatus(std::string(descriptor.title),
                                  readRefreshStatus(providerCataloguePath(sources.cacheDirectory, provider)));
        }
    }
    return result;
}

fs::path remoteChartArchive(const ChartSources& sources, const std::string& id) {
    return remoteArchive(sources, id);
}

std::vector<EncReliefCell> cachedEncReliefCells(const ChartSources& sources, std::stop_token stop) {
    const auto cache = fs::weakly_canonical(fs::absolute(sources.cacheDirectory));
    const auto cached = discoverCachedEncSources(cache, sources.enableNoaa, sources.providers,
        sources.providerCatalogue, stop, sources.resources.get());
    const auto report = [](std::string_view source, std::string_view failure) {
        std::clog << "ENC relief source " << source << " could not be read. " << failure << '\n';
    };
    for (const auto& error : cached.errors) report("discovery", error);

    std::map<std::string, EncReliefCell, std::less<>> cells;
    const auto add = [&](const std::string& id, const ChartInventoryCell& cell, EncSource input,
                         std::shared_ptr<const DatasetGeneration> generation = {}) {
        const auto bounds = ChartInventory{.cells = {cell}, .errors = {}, .deferred = {}}.projectedBounds();
        const auto band = cell.provider != ChartProvider::noaa && cell.provider != ChartProvider::local
            ? chartBandForScale(cell.compilationScale) : cell.usageBand;
        if (bounds.valid()) cells.try_emplace(id, EncReliefCell{cell.cell, bounds, std::move(input),
            cell.compilationScale, band, std::move(generation)});
    };
    const auto inventoryPath = cache / "chart-inventory.sqlite";
    if (fs::is_regular_file(inventoryPath)) {
        fs::path featureDatabase;
#ifdef BBN_HAS_FEATURE_DATABASE
        std::optional<FeatureStore> featureStore;
        const auto requested = sources.featureDatabase.empty() ? cache / "features.sqlite" : sources.featureDatabase;
        if (fs::is_regular_file(requested)) {
            try {
                featureDatabase = fs::canonical(requested);
                featureStore.emplace(featureDatabase, FeatureStore::Mode::readOnly,
                                     FeatureStore::Options{.resources = sources.resources});
            } catch (const std::exception& error) {
                report(requested.string(), error.what());
            }
        }
#endif
        const InventoryStore inventory(inventoryPath);
        for (const auto& revision : inventory.candidates("installed", {-180, -90, 180, 90})) {
            checkStop(stop);
            auto cell = revision.cell;
            const auto provider = cell.provider;
            const bool enabled = provider == ChartProvider::noaa ? sources.enableNoaa :
                provider == ChartProvider::local || std::ranges::find(sources.providers, provider) != sources.providers.end();
            if (!enabled || isRasterProvider(provider) || provider == ChartProvider::openseamap ||
                revision.status == InventoryStatus::withdrawn ||
                revision.generationManifest.empty()) continue;
            try {
                const DatasetVersionRef version{cell.source.string(), cell.member, cell.fingerprint};
                bool indexed = false;
#ifdef BBN_HAS_FEATURE_DATABASE
                if (featureStore) {
                    const auto metadata = featureStore->metadata(version);
                    indexed = metadata && metadata->recordCount && metadata->metadata.cell == cell.cell;
                    if (indexed && !cell.compilationScale) cell.compilationScale = metadata->metadata.compilationScale;
                }
#endif
                const auto generation = std::make_shared<DatasetGeneration>(cache, version,
                    indexed ? featureDatabase : fs::path{}, stop);
                const auto manifest = readGenerationManifest(cache, revision);
                if (!indexed && !fs::is_regular_file(manifest.source)) {
                    throw std::runtime_error("Installed ENC source is missing");
                }
                add(revision.identity, cell, {manifest.source, cell.archiveIndex, cell.fingerprint,
                    updateNumber(cell.update)}, generation);
            } catch (const std::exception& error) {
                checkStop(stop);
                report(revision.identity, error.what());
            }
        }
    }

    std::map<std::pair<fs::path, std::string>, std::string> rawIds;
    std::set<fs::path> rawPaths;
    for (const auto& [id, archive] : cached.archives) {
        checkStop(stop);
        if (cells.contains(id) || archive.extension() != ".zip") continue;
        const auto provider = cached.providerCatalogue->find(id);
        // A current catalogue with both coverage and scale provides a candidate
        // footprint. Without a scale, probe the ENC so overlapping charts rank correctly.
        try {
            if (provider != cached.providerCatalogue->end() && provider->second.compilationScale &&
                !provider->second.coverage.empty() &&
                advertisedPackageVersion(archive, provider->second)) {
                const auto cell = provider->second.inventoryCell(cache);
                const auto fingerprint = encSourcesFingerprint({archive}, stop, {}, cache);
                add(id, cell, {archive, {}, fingerprint, updateNumber(cell.update)});
                if (cells.contains(id)) continue;
            }
            const auto path = fs::canonical(archive);
            rawPaths.insert(path);
            const auto name = provider == cached.providerCatalogue->end() ? id : provider->second.cell;
            rawIds.try_emplace(std::pair{path, name}, id);
        } catch (const std::exception& error) {
            checkStop(stop);
            report(id, error.what());
        }
    }
    if (!rawPaths.empty()) {
        const std::vector inputs(rawPaths.begin(), rawPaths.end());
        auto inventory = discoverLocalChartInventory(inputs, cache, stop, sources.resources.get());
        const auto deferred = inventory.deferred.size();
        for (std::size_t attempt = 0; attempt < deferred && !inventory.deferred.empty(); ++attempt) {
            retryLocalChartInventory(inventory, cache, stop, sources.resources.get());
        }
        for (const auto& error : inventory.errors) report("metadata", error);
        for (const auto& cell : inventory.deferred) report(cell.source.string(), "Metadata memory budget unavailable");
        for (auto& cell : inventory.cells) {
            checkStop(stop);
            cell.cell = fs::path(cell.member).stem().string();
            const auto id = rawIds.find({cell.source, cell.cell});
            if (id == rawIds.end()) continue;
            auto expectedUpdate = updateNumber(cell.update);
            if (const auto provider = cached.providerCatalogue->find(id->second);
                provider != cached.providerCatalogue->end()) {
                cell.provider = provider->second.provider;
                if (advertisedPackageVersion(cell.source, provider->second)) {
                    if (const auto advertised = updateNumber(provider->second.update)) expectedUpdate = advertised;
                }
            }
            add(id->second, cell, {cell.source, cell.archiveIndex, cell.fingerprint, expectedUpdate});
        }
    }
    std::vector<EncReliefCell> result;
    result.reserve(cells.size());
    for (auto& [id, cell] : cells) result.push_back(std::move(cell));
    return result;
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
        if (!descriptor.readCatalogue) continue;
        if (provider == ChartProvider::openseamap && !openseamapRadiusOverlapsCoverage(longitudeLatitude, radiusNm)) {
            if (onProgress) onProgress({0, 0, "OpenSeaMap: radius lies outside the supported footprint"});
            continue;
        }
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
            try {
                if (sources.offline && !fs::is_regular_file(providerCataloguePath(sources.cacheDirectory, provider))) {
                    if (sources.automaticRegionalProviders) continue;
                    throw std::runtime_error("catalogue is not cached");
                }
                const auto catalogue = openProviderDownloadCatalogue(provider, sources.cacheDirectory,
                    sources.catalogueRefresh, sources.offline, stop, sources.resources.get());
                catalogues->insert(catalogue->begin(), catalogue->end());
            } catch (const std::exception& failure) {
                ++failures;
                progress(0, 0, std::string(descriptor.title) + ": " + failure.what());
            }
        }
        sources.providerCatalogue = std::move(catalogues);
    }
    OpenSeaMapRadiusSelection openSeaMap;
    if (std::ranges::find(providers, ChartProvider::openseamap) != providers.end()) {
        openSeaMap = selectOpenSeaMapRadius(longitudeLatitude, radiusNm, *sources.providerCatalogue,
                                           sources.cacheDirectory, stop);
        std::ostringstream description;
        description << std::fixed << std::setprecision(3)
                    << "OpenSeaMap: " << openSeaMap.supportedFraction * 100.0 << "% of radius in the supported footprint, "
                    << openSeaMap.sourceFraction * 100.0 << "% in selected raw extract footprints, "
                    << (1.0 - openSeaMap.sourceFraction) * 100.0 << "% without an OpenSeaMap extract";
        progress(0, 0, std::move(description).str());
        if (!openSeaMap.ids.empty()) {
            progress(0, 0, "OpenSeaMap downloads whole regional PBFs. Installed chart geometry is determined during preparation.");
        }
        if (openSeaMap.marineWater) {
            auto catalogue = std::make_shared<ProviderCatalogue>(*sources.providerCatalogue);
            ProviderCell water;
            water.provider = ChartProvider::openseamap;
            water.cell = water.packageId = openSeaMapMarineWaterPackage;
            water.packageUrl = water.packageVersion = openSeaMapMarineWaterUrl;
            water.packageExtension = ".zip";
            const auto id = water.id();
            catalogue->emplace(id, std::move(water));
            sources.providerCatalogue = std::move(catalogue);
            openSeaMap.ids.push_back(id);
            progress(0, 0, "OpenSeaMap coastal sources use a shared FOSSGIS ocean polygon archive (~870 MiB when uncached).");
        }
    }
    std::vector<ChartInventoryCell> regional;
    for (const auto& [id, cell] : *sources.providerCatalogue) {
        if (stop.stop_requested()) return;
        if (cell.installedOnly() || std::ranges::find(providers, cell.provider) == providers.end()) continue;
        if (cell.provider == ChartProvider::openseamap &&
            std::ranges::find(openSeaMap.ids, id) == openSeaMap.ids.end()) continue;
        regional.push_back(cell.inventoryCell(sources.cacheDirectory));
    }
    // A publisher catalogue can overlap regional coverage. The viewport's
    // regional display preference is not a download selection rule.
    const bool includeNoaa = sources.enableNoaa &&
        (!sources.offline || !sources.automaticRegionalProviders ||
         fs::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt"));
    const bool onlyOpenSeaMap = sources.providers.size() == 1 && sources.providers.front() == ChartProvider::openseamap;
    if (sources.offline && !includeNoaa && regional.empty() && openSeaMap.ids.empty() && !onlyOpenSeaMap) {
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
    cells.insert(cells.end(), openSeaMap.ids.begin(), openSeaMap.ids.end());
    std::set<fs::path> packages;
    std::erase_if(cells, [&](const auto& id) { return !packages.insert(remoteArchive(sources, id)).second; });

    if (cells.empty()) {
        progress(0, 0, "No chart packages selected within the radius");
    } else if (sources.offline) {
        for (std::size_t index = 0; index < cells.size() && !stop.stop_requested(); ++index) {
            const auto& cell = cells[index];
            const bool present = fs::is_regular_file(remoteArchive(sources, cell));
            failures += !present;
            progress(index + 1, cells.size(), cell + (present ? ": cached" : ": archive not cached"));
        }
    } else if (!stop.stop_requested()) {
        RemoteDownloads downloads(sources, cells, cells.size(), nullptr, Priority::visibleChart, stop);
        for (std::size_t completed = 0; completed < cells.size(); ++completed) {
            auto result = downloads.takeNext(stop);
            if (!result) return;
            auto& [index, download] = *result;
            const auto& cell = cells[index];
            try {
                if (download.error) std::rethrow_exception(download.error);
                if (!download.refreshFailure.empty()) throw std::runtime_error(download.refreshFailure);
                progress(completed + 1, cells.size(), cell + (download.downloadedAlias ? ": downloaded" : ": cached"));
            } catch (const std::exception& failure) {
                ++failures;
                progress(completed + 1, cells.size(), cell + ": " + failure.what());
            }
        }
    }
    if (failures && !stop.stop_requested()) {
        throw std::runtime_error("Some chart catalogues or packages could not be cached");
    }
}

std::string importOpenSeaMap(const ChartSources& sources, const fs::path& input, std::string_view name,
                            const fs::path& water, const fs::path& land, std::stop_token stop) {
    const auto raw = fs::canonical(input);
    const auto xml = raw.extension() == ".osm";
    if ((!xml && raw.extension() != ".pbf") || !fs::is_regular_file(raw) || !fs::file_size(raw)) {
        throw std::invalid_argument("OpenSeaMap import expects a nonempty .osm.pbf or .osm file");
    }
    const auto permittedName = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-";
    if (!name.empty() && (name.size() > 100 || name.find_first_not_of(permittedName) != name.npos)) {
        throw std::invalid_argument("OpenSeaMap import ID must contain only letters, digits, underscores or hyphens");
    }
    const auto id = "local-" + (name.empty() ? fingerprint({}, stop, raw.string()).substr(0, 24) : std::string(name));
    const auto cache = fs::weakly_canonical(fs::absolute(sources.cacheDirectory));
    const auto packages = cache / "providers" / "openseamap" / "packages";
    const auto immutable = packages / ".imports" / id;
    fs::create_directories(immutable);
    const auto filename = id + (xml ? ".osm" : ".pbf");
    const auto saved = packages / filename;
    const auto alternate = packages / (id + (xml ? ".pbf" : ".osm"));
    const CacheLock cellLock(packages / ("openseamap:" + id + ".cell.lock"), stop);
    const CacheLock packageLock(saved.string() + ".lock", stop);
    const auto regularSurface = [](const fs::path& path) {
        return path.empty() || (path.extension() == ".geojson" && fs::is_regular_file(path));
    };
    if (!regularSurface(water) || !regularSurface(land)) {
        throw std::invalid_argument("OpenSeaMap coastal surfaces must be local WGS 84 .geojson files");
    }
    std::vector<fs::path> files{raw};
    auto provenance = "OSM extract " + raw.string();
    if (!water.empty()) {
        files.push_back(fs::canonical(water));
        provenance += "\nMarine water geometry " + files.back().string();
    }
    if (!land.empty()) {
        files.push_back(fs::canonical(land));
        provenance += "\nLand geometry " + files.back().string();
    }
    const auto revision = fingerprint(files, stop, provenance, cache);
    const auto destination = immutable / revision;
    const auto source = destination / filename;
    std::error_code error;
    const auto previous = fs::canonical(saved, error);
    if (previous == source) return "openseamap:" + id;
    const auto priorFormat = fs::canonical(alternate, error);
    if (!fs::is_regular_file(source)) {
        std::uintmax_t bytes = 0;
        for (const auto& file : files) bytes += fs::file_size(file);
        if (bytes > fs::space(immutable).available) throw ResourcePressure("Insufficient disk for OpenSeaMap import");
        auto disk = sources.resources ? sources.resources->tryReserve(ResourceKind::disk, bytes) :
                                        std::optional<ResourceReservation>{ResourceReservation{}};
        if (!disk) throw ResourcePressure("OpenSeaMap import exceeds the disk cache budget");
        const TemporaryDirectory staging(immutable);
        const auto stagedSource = staging.path() / filename;
        copyGenerationInput(raw, stagedSource, stop);
        if (!xml) validateOpenSeaMapPbf(stagedSource, stop);
        if (!water.empty()) copyGenerationInput(water, stagedSource.string() + ".water.geojson", stop);
        if (!land.empty()) copyGenerationInput(land, stagedSource.string() + ".land.geojson", stop);
        const auto meta = stagedSource.string() + ".source-url";
        publishFile(meta, {std::span(reinterpret_cast<const std::uint8_t*>(provenance.data()), provenance.size())}, true);
        if (fingerprint(files, stop, provenance, cache) != revision) {
            throw std::runtime_error("OpenSeaMap import changed while copying");
        }
        for (const auto& file : fs::directory_iterator(staging.path())) syncGenerationArtifact(file.path(), cache);
        fs::rename(staging.path(), destination);
        syncGenerationArtifact(source, cache);
    }
    publishOpenSeaMapAlias(source, saved, stop);
    syncGenerationArtifact(source, cache);
    if (!priorFormat.empty()) fs::remove(alternate, error);
    for (const auto& old : {previous, priorFormat}) {
        if (old != source && old.parent_path().parent_path() == immutable) fs::remove_all(old.parent_path(), error);
    }
    return "openseamap:" + id;
}

fs::path defaultCacheDirectory() {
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
    if (!catalogue_) return std::nullopt;
    const auto found = catalogue_->find(cell);
    if (found == catalogue_->end()) return std::nullopt;
    return Package{found->second.provider, found->second.packageId};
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
    for (const auto& [cell, task] : cells_) {
        if (!wanted.contains(cell)) task.stop.request_stop();
    }
    for (const auto& [id, transfer] : packages_) {
        if (!wantedPackages.contains(id)) transfer.stop.request_stop();
    }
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
    if (found != packages_.end()) found->second.active = active;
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
    ChartLoader loader(*pool);
    loader.stream(sources, [&](Chart chart) {
        if (chart.managedMemory) chart.managedMemory->reclassify(ResourceKind::decodedChart);
        onChart(std::move(chart));
    }, onProgress, stop);
}

struct ChartLoader::Impl {
    explicit Impl(WorkerPool& workers) : pool(workers) {}

    WorkerPool& pool;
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
                if (needsVector) compiler->prepareVector(sources, stop, parallelIndexReads);
                compiler->updateSafety(sources, stop, needsVector);
            }).get();
        } else {
            compiler->updateSafety(sources, stop, needsVector);
        }
        return *compiler;
    }
};

ChartLoader::ChartLoader(WorkerPool& pool) : impl_(std::make_unique<Impl>(pool)) {}
ChartLoader::~ChartLoader() = default;

void ChartLoader::reusePortrayal(const ChartLoader& prepared) {
    if (!impl_->compiler && prepared.impl_->compiler) {
        impl_->sharedPortrayal = prepared.impl_->compiler->vectorPortrayal();
    }
}

bool ChartLoader::isCurrentGeneration(const Chart& chart) const {
    if (!impl_->compiler || !chart.generation) return false;
    const auto& version = chart.generation->version();
    const auto matches = [&](std::string_view identity) {
        const auto head = impl_->compiler->inventory().active("installed", identity, false);
        return head && DatasetVersionRef{head->cell.source.string(),
            head->cell.provider == ChartProvider::noaa ? std::string{} : head->cell.member, head->cell.fingerprint} == version;
    };
    return matches(chart.id()) || matches(inventoryKey(version.source, version.member));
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
    PreparationBatch batch(pool, ahead);
    RemoteDownloads downloads(sources, cells, ahead, &batch, priority, stop, cancellation);
    const auto& compiler = ensureCompiler(priority, needsVector);
    batch.run(cells.size(), stop, [&](std::size_t index) {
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
        batch.post(index, priority, [&, sourceIndex, download = std::move(*source)]() mutable {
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
                auto chart = provider
                    ? loadProviderCell(sources, compiler, *provider, token, warmOnly, download.refreshFailure)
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
            const auto saved = remoteArchive(sources, cell);
            const auto status = readRefreshStatus(saved);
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
                               const std::function<void(Chart)>& onChart, std::stop_token stop) {
    prepareRemote(impl_->pool, sources, cells, stop, false, Priority::nearbyChart,
        [&](Priority priority, bool needsVector) -> const ChartCompiler& {
            return impl_->prepareCompiler(sources, stop, priority, needsVector);
        },
        [&](std::size_t, PreparationResult result) {
            if (result.chart && !stop.stop_requested()) onChart(std::move(*result.chart));
        });
}

void ChartLoader::warmRemote(const ChartSources& sources, const std::vector<std::string>& cells,
                           const std::function<void(const std::string&)>& onWarmed, std::stop_token stop) {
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
        });
}

void ChartLoader::warmCached(const ChartSources& sources, std::span<const ChartInventoryCell* const> local,
                             std::span<const std::string> remote,
                             const std::function<void(const std::string&, std::exception_ptr)>& onFinished,
                             std::stop_token stop, Priority priority) {
    if ((local.empty() && remote.empty()) || stop.stop_requested()) return;
    const bool parallelIndexReads = sources.meshRequest.verifyFrames && priority == Priority::visibleChart &&
                                    impl_->pool.size() > 1;
    const auto& compiler = impl_->prepareCompiler(sources, stop, priority, true, parallelIndexReads);
    auto cached = sources;
    cached.offline = true;
    cached.meshRequest = {};
    cached.meshRequest.verifyFrames = sources.meshRequest.verifyFrames;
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
    PreparationBatch batch(impl_->pool);
    batch.run(local.size() + remote.size(), stop, [&](std::size_t index) {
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
            for (const auto& revision : inventory.candidates("installed", view, ChartProvider::noaa)) {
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
            const bool overview = viewport.maxUsageBand <= 1 || viewport.area.north - viewport.area.south > 20;
            const bool includeNoaa = noaaCatalogueForView(sources, requestedProviders);
            if (overview && !includeNoaa) return;

            std::vector<ChartInventoryCell> advertised;
            if (!overview) {
                advertised.reserve(sources.providerCatalogue->size());
                for (const auto& [id, cell] : *sources.providerCatalogue) {
                    advertised.push_back(cell.inventoryCell(sources.cacheDirectory));
                }
            }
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
