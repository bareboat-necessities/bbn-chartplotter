/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

static std::size_t cachedDecoderBytes(const ChartSources& sources, const std::string& id) {
    const auto* cell = remoteProviderCell(sources, id);
    return cell && cell->osea ? oseaSliceReservation(cell->osea->length, cell->osea->depthBytes) : 0;
}

#ifdef CHART_API_HAS_FEATURE_DATABASE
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
                             std::stop_token stop, Priority priority, unsigned maximumJobs) {
    if ((local.empty() && remote.empty()) || stop.stop_requested()) return;
    const bool parallelIndexReads = impl_->pool.size() > 1 &&
        ((sources.meshRequest.verifyFrames && priority == Priority::visibleChart) ||
         (priority == Priority::nearbyChart && impl_->purpose == Purpose::display));
#ifdef CHART_API_HAS_FEATURE_DATABASE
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
#ifdef CHART_API_HAS_FEATURE_DATABASE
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
    const auto warmRemoteCell = [&](const std::string& id, InitialCell* initial = nullptr) {
        std::string failure;
        if (const auto* provider = remoteProviderCell(cached, id); provider &&
            !isRasterProvider(provider->provider) &&
            (fs::is_regular_file(providerPackagePath(compiler.cacheDirectory(), *provider)) ||
             (provider->osea && cachedOseaSlice(providerPackagePath(compiler.cacheDirectory(), *provider), *provider, stop)))) {
            loadProviderCell(cached, compiler, *provider, stop, true, failure, true, {}, initial);
            if (!failure.empty()) throw std::runtime_error(failure);
        } else if (const auto installed = compiler.inventory().active("installed", id, false);
                   installed && !installed->generationManifest.empty() && !isRasterProvider(installed->cell.provider)) {
            if (cached.meshRequest.verifyFrames && installed->cell.provider == ChartProvider::noaa) {
                loadNoaa(cached, compiler, normalizeNoaaCell(id), stop, failure, nullptr, true);
            } else {
                loadPublished(compiler, *installed, stop, cached.meshRequest, true);
            }
        } else {
            loadNoaa(cached, compiler, normalizeNoaaCell(id), stop, failure, nullptr, true, false, initial);
        }
    };
    const bool limitDecoders = parallelIndexReads && cached.resources;
    CachedPreparationWindow memory(limitDecoders ? cached.resources->snapshot().budget.temporaryBytes : 0,
                                   priority == Priority::nearbyChart);
    const auto decoder = [&](std::size_t index) {
        return limitDecoders && index >= local.size() ? cachedDecoderBytes(cached, remote[index - local.size()]) : 0;
    };
#ifdef CHART_API_BACKGROUND_PUBLICATION
    // Another lane or process holds these cells. Wait for them only after
    // every cell of this batch is published and unlocked.
    std::vector<std::string> busy;
    std::unique_ptr<BackgroundPublication> publication;
    if (impl_->purpose == Purpose::display && remote.size() > 1 && !cached.meshRequest.verifyFrames) {
        publication = std::make_unique<BackgroundPublication>(compiler, remote.size());
    }
    const auto published = [&](std::size_t index, std::exception_ptr error) { onFinished(remote[index], error); };
    const auto stageRemoteCell = [&](std::size_t index) {
        const auto& id = remote[index];
        const auto* provider = remoteProviderCell(cached, id);
        // Cells of other providers can share an archive, and so a generation.
        auto* initial = publication && (!provider || provider->osea) ? publication->stage(index, id) : nullptr;
        try {
            warmRemoteCell(id, initial);
        } catch (const std::exception& failure) {
            if (!initial) throw;
            // Also unlocks a cancelled cell. The publication can outlive this batch.
            const auto unstaged = publication->discard(index, id, failure);
            if (stop.stop_requested()) throw;
            switch (unstaged) {
                case BackgroundPublication::Unstaged::failed: throw;
                case BackgroundPublication::Unstaged::installed: return PreparationResult{.warmed = true};
                case BackgroundPublication::Unstaged::busy: return PreparationResult{};
            }
        }
        const bool staged = initial && initial->generation;
        if (staged) publication->add(index);
        return PreparationResult{.warmed = true, .staged = staged};
    };
#else
    const auto stageRemoteCell = [&](std::size_t index) {
        warmRemoteCell(remote[index]);
        return PreparationResult{.warmed = true};
    };
#endif
    PreparationBatch batch(impl_->pool, 0, maximumJobs);
    batch.run(local.size() + remote.size(), stop, [&](std::size_t index) {
        if (!memory.admit(decoder(index))) return false;
        batch.post(index, priority, [&, index] {
            checkStop(stop);
            if (index < local.size()) {
                const auto& cell = *local[index];
                loadLocalGeneration(compiler, cell.source, cell.member, cell.archiveIndex, cell.fingerprint,
                                    stop, cached.meshRequest, true);
                return PreparationResult{.warmed = true};
            }
            return stageRemoteCell(index - local.size());
        });
        return true;
    }, [&](std::size_t index, PreparationResult result) {
        memory.release(decoder(index));
#ifdef CHART_API_BACKGROUND_PUBLICATION
        if (publication) publication->deliver(published);
        if (result.staged) return true;
        if (!result.warmed && !result.error) {
            busy.push_back(remote[index - local.size()]);
            return true;
        }
#endif
        if (!stop.stop_requested()) {
            onFinished(index < local.size() ? local[index]->id() : remote[index - local.size()], result.error);
        }
        return true;
    });
#ifdef CHART_API_BACKGROUND_PUBLICATION
    if (publication) {
        batch.wait();
        publication->finish(published, stop);
        impl_->overtaken.keep(std::move(publication));
    }
    for (const auto& id : busy) {
        if (stop.stop_requested()) break;
        std::exception_ptr failure;
        try {
            impl_->pool.submit(priority, [&] { warmRemoteCell(id); }).get();
        } catch (const std::exception&) {
            failure = std::current_exception();
        }
        if (!stop.stop_requested()) onFinished(id, failure);
    }
#endif
}

} // namespace chart
