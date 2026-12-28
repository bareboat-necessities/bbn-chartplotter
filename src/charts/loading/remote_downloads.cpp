/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

namespace chart_loading {

void checkStop(const std::stop_token& stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("Chart preparation canceled");
    }
}

TemporaryDirectory::TemporaryDirectory(const fs::path& parent) {
    auto pattern = (parent / ".staging-XXXXXX").string();
    if (chart::platform::mkdtemp(pattern.data()) == nullptr) {
        throw std::system_error(errno, std::generic_category(), "Create staging directory");
    }
    path_ = std::move(pattern);
}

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

void observeLifecycle(InventoryStore& inventory, const InventoryGenerationKey& key,
                      const InventoryObservation& state) {
    try {
        inventory.recordState(key, state);
    } catch (const std::exception& failure) {
        std::osyncstream(std::cerr) << key.identity << " lifecycle: " << failure.what() << '\n';
    }
}

RefreshStaging::~RefreshStaging() {
    discardChartDownload(archive_);
    // Succeeds only once no partial download remains.
    std::error_code ignored;
    fs::remove(path_, ignored);
}

StagedNoaaCell::StagedNoaaCell(const fs::path& directory, const std::string& id, std::shared_ptr<CacheLock> held,
               std::stop_token stop, bool conditional)
    : lock(std::move(held)), staging(directory, id),
      archive(downloadNoaaCell(id, staging.path(), true, stop,
                               conditional ? directory / (id + ".zip") : fs::path{})) {}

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

OriginTransfer::OriginTransfer(std::string_view url, unsigned maximum, std::stop_token stop)
    : origin_(url.substr(0, url.find('/', std::string_view("https://").size()))) {
    std::unique_lock lock(transfers_.mutex);
    if (!transfers_.changed.wait(lock, stop, [&] {
            const auto found = transfers_.count.find(origin_);
            return found == transfers_.count.end() || found->second < maximum;
        })) checkStop(stop);
    checkStop(stop);
    ++transfers_.count[origin_];
}

OriginTransfer::~OriginTransfer() {
    const std::lock_guard lock(transfers_.mutex);
    if (--transfers_.count.at(origin_) == 0) transfers_.count.erase(origin_);
    transfers_.changed.notify_all();
}

// A missing advertised companion is an independent cold input even when
// the geography is already prepared, or comes from a pack without depth.
static bool needsOseaDepth(const ProviderCell* cell) {
    if (!cell || !cell->osea || cell->osea->depthPath.empty() || cell->osea->localEvaluation)
        return false;
    std::error_code error;
    return fs::file_size(cell->osea->depthPath, error) != cell->osea->depthBytes || bool(error);
}

RemoteDownloads::RemoteDownloads(const ChartSources& sources, const std::vector<std::string>& cells, std::size_t ahead,
              PreparationBatch* preparation, Priority priority, std::stop_token stop,
              CellCancellation* skip , bool verifyCached )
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
            if (provider && packedChart(id, provider->completeVersion())) return true;
            if (needsOseaDepth(provider)) return false;
            if (packedChart(id, provider ? provider->version() : std::string{})) return true;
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
        workers_.emplace_back([this, mounts = currentPacks()](std::stop_token stop) {
            PackScope scope(mounts);
            download(stop);
        });
    }
}

auto RemoteDownloads::take(std::size_t index, bool replacement) -> std::optional<DownloadResult> {
    if (offline_ || (index < localCount_ && !replacement)) return DownloadResult{};
    const std::lock_guard lock(mutex_);
    auto result = results_.extract(index);
    if (result.empty()) return std::nullopt;
    return std::move(result.mapped());
}

auto RemoteDownloads::takeNext(std::stop_token stop) -> std::optional<std::pair<std::size_t, DownloadResult>> {
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, stop, [&] { return !results_.empty(); }) || stop.stop_requested()) return {};
    auto result = results_.extract(results_.begin());
    return std::pair{originalIndex(result.key()), std::move(result.mapped())};
}

void RemoteDownloads::advance(std::size_t index) {
    if (offline_ || index < localCount_) return;
    const std::lock_guard lock(mutex_);
    limit_ = std::min(limit_ + 1, cells_.size());
    changed_.notify_all();
}

void RemoteDownloads::replace(std::size_t index) {
    const std::lock_guard lock(mutex_);
    retries_.push_back(index);
    changed_.notify_one();
}

void RemoteDownloads::completed(std::size_t index, DownloadResult result) {
    {
        const std::lock_guard lock(mutex_);
        results_.insert_or_assign(index, std::move(result));
    }
    if (preparation_) preparation_->wake();
    else changed_.notify_all();
}

void RemoteDownloads::download(std::stop_token stop) {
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
        const auto packed = [&](const std::string& version) {
            return reusePackedChart(cell, version, saved, sources_.refreshCachedCells ? policy_ : RefreshPolicy{},
                                    refreshNow());
        };
        // A pack that holds the advertised depth needs no companion file.
        if (preparation_ && !refresh && ((provider && packed(provider->completeVersion())) ||
                (!needsOseaDepth(provider) && packed(provider ? provider->version() : std::string{})))) {
            completed(index, std::move(result));
            continue;
        }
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
            // A preview may be the complete page (especially at coarse
            // scales). Both initial display and preview need the advertised
            // supplement; geometry remains usable if the transfer fails.
            const auto acquireDepth = [&] {
                if (!preparation_ || !needsOseaDepth(provider)) return;
                try {
                    const OriginTransfer origin(provider->downloadUrl(), chartProvider(provider->provider).perOrigin, cellToken);
                    cacheOseaDepth(*provider, false, cellToken, resources_.get(), priority_);
                } catch (const std::exception& error) {
                    checkStop(cellToken);
                    std::osyncstream(std::clog) << "Optional OSEA depth unavailable for " << cell << ": " << error.what() << '\n';
                }
            };
            const bool predicted = !preparation_ && priority_ == Priority::nearbyChart;
            if (!existed && (preparation_ || predicted) && provider && provider->osea && !replace &&
                cachedOseaSlice(saved, *provider, cellToken)) {
                sourceLock.reset();
                acquireDepth();
                completed(index, std::move(result));
                continue;
            }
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
                bool ranged = false;
                if (immutable && !existed && !replace && (predicted || (preparation_ && sources_.meshRequest.viewport))) {
                    std::vector<const ProviderCell*> nearby;
                    for (auto i = index+1; i < std::min(index+17, cells_.size()); ++i) {
                        auto next = remoteProviderCell(sources_, this->cell(i));
                        if (next && next->osea && next->archiveId() == provider->archiveId()) nearby.push_back(next);
                    }
                    ranged = fetchOseaRange(saved, incoming, *provider, std::move(nearby), cellToken);
                }
                if (ranged) {
                    noteRefresh(saved);
                    changedPackage = true;
                } else {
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
                }
                if (immutable && fs::is_regular_file(saved)) {
                    std::error_code ignored;
                    fs::remove(saved.string() + ".ranges", ignored);
                }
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
            acquireDepth();
            if (inventory_ && startedTransfer) {
                const auto path = result.staged ? result.staged->archive :
                    immutable && !fs::is_regular_file(saved) ? fs::path(saved.string() + ".ranges") : saved;
                std::error_code error;
                const auto bytes = fs::file_size(path, error);
                observe({SourceAvailability::local, {}, {}, path.lexically_relative(sources_.cacheDirectory),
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

} // namespace chart_loading

} // namespace chart
