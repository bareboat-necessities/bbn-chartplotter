/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

namespace chart_loading {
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

// A writable archive or verified range supplies the whole tile. Only
// substitute a regional pack for it when the revision also matches.
static bool independentOseaSource(const ChartSources& sources, const ProviderCell* cell, std::stop_token stop) {
    return sources.offline && cell && cell->osea &&
           cachedOseaSource(providerPackagePath(sources.cacheDirectory, *cell), *cell->osea, stop);
}

template <class EnsureCompiler, class Deliver>
void prepareRemote(WorkerPool& pool, const ChartSources& sources, const std::vector<std::string>& cells,
                 std::stop_token stop, bool warmOnly, Priority priority, EnsureCompiler ensureCompiler, Deliver deliver,
                 CellCancellation* cancellation = nullptr,
                 [[maybe_unused]] OvertakenPublications* overtaken = nullptr, std::size_t maximumJobs = 0) {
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
#ifdef CHART_API_BACKGROUND_PUBLICATION
    // Outlives the workers, which fill its cells.
    std::unique_ptr<BackgroundPublication> publication;
#endif
    PreparationBatch batch(pool, ahead, maximumJobs);
    RemoteDownloads downloads(sources, cells, ahead, &batch, priority, stop, cancellation);
    const auto& compiler = ensureCompiler(priority, needsVector);
#ifdef CHART_API_BACKGROUND_PUBLICATION
    if (overtaken && needsVector && !sources.meshRequest.verifyFrames) {
        publication = std::make_unique<BackgroundPublication>(compiler, cells.size());
    }
    const auto published = [&](std::size_t index, std::exception_ptr error) {
        deliver(downloads.originalIndex(index), {.error = error, .warmed = !error});
    };
#endif
    const auto reportRefresh = [&](const std::string& cell, const PreparationResult& result) {
        if (!sources.refreshStatus || (result.refreshFailure.empty() && !result.error)) return;
        auto status = readRefreshStatus(remoteChartArchive(sources, cell));
        if (status.failure.empty()) status.failure = result.refreshFailure;
        if (!status.failure.empty()) sources.refreshStatus(cell, std::move(status));
    };
    batch.run(cells.size(), stop, [&](std::size_t index) {
        const auto* provider = remoteProviderCell(sources, downloads.cell(index));
        std::size_t bytes{};
        // Full-cell display (including offline snapshots) spools the same
        // decoder frames as a viewport request and must share its budget.
        if (budget && provider && provider->osea) {
            bytes = oseaSliceReservation(provider->osea->length, provider->osea->depthBytes);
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
            if ((!installed || installed->generationManifest.empty()) && !packedChart(cell)) {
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
        // The viewer can reuse a pool created before its engine. Use the
        // same live mounts as selection and acquisition, including packs
        // added or removed while the chart is open.
        batch.post(index, workPriority, [&, index, sourceIndex, mounts = currentPacks(),
                                         download = std::move(*source)]() mutable {
            PackScope scope(mounts);
            checkStop(stop);
            const auto& cell = cells[sourceIndex];
            const auto saved = remoteArchive(sources, cell);
            const auto* descriptor = remoteProviderCell(sources, cell);
            if (warmOnly && !fs::is_regular_file(saved) &&
                !(descriptor && descriptor->osea && cachedOseaSlice(saved, *descriptor, stop)) &&
                !compiler.inventory().active("installed", cell, /*includeCoverage=*/false) && !packedChart(cell)) {
                return PreparationResult{};
            }
            // Stop with the batch or when the view no longer shows this cell.
            std::stop_source either;
            const std::stop_callback batchStop(stop, [&] { either.request_stop(); });
            std::optional<std::stop_callback<std::function<void()>>> cellStop;
            if (cancellation) cellStop.emplace(cancellation->token(cell), [&] { either.request_stop(); });
            const auto token = either.get_token();
            InitialCell* initial = nullptr;
            try {
                if ((!download.checked && !download.staged && !download.downloadedAlias) || download.error) {
                    // Online acquisition still owns newer advertised versions.
                    // A locally activated generation takes precedence on ties.
                    const bool advertised = descriptor && descriptor->osea && !sources.offline && !download.error;
                    auto wanted = descriptor ? descriptor->completeVersion() : std::string{};
                    auto packed = packedChart(cell, advertised ? wanted : std::string{});
                    // Without the depth file, a pack may still match the geography.
                    if (descriptor && (!packed || packed->revision.providerFingerprint != wanted)) {
                        wanted = descriptor->version();
                        if (!packed) packed = packedChart(cell, wanted);
                    }
                    if (packed) {
                        const auto local = compiler.inventory().active("installed", cell, false);
                        // Offline selection uses the whole installed generation,
                        // even when the regional pack has a newer edition.
                        const bool preferLocal = local && localGenerationAvailable(compiler.cacheDirectory(), *local) &&
                            ((sources.offline && descriptor && descriptor->osea) ||
                            (descriptor ? (local->providerFingerprint == wanted ||
                                           packed->revision.providerFingerprint != wanted)
                                        : std::pair{updateNumber(local->cell.edition), updateNumber(local->cell.update)} >=
                                          std::pair{updateNumber(packed->revision.cell.edition),
                                                    updateNumber(packed->revision.cell.update)}));
                        const bool independent = independentOseaSource(sources, descriptor, token);
                        if (!preferLocal && (!independent || packed->revision.providerFingerprint == wanted)) {
                            auto page = loadPacked(compiler, *packed, token, sources.meshRequest, warmOnly,
                                                   sources.offline && !independent);
                            return PreparationResult{.chart = std::move(page), .warmed = warmOnly,
                                .refreshFailure = download.error ? "Using a prepared pack after a download failure" : ""};
                        }
                    }
                }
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
#ifdef CHART_API_BACKGROUND_PUBLICATION
                // Cells of other providers can share an archive, and so a generation.
                if (publication && !download.staged && (!provider || provider->osea)) {
                    initial = publication->stage(index, cell);
                }
#endif
                auto chart = provider
                    ? loadProviderCell(sources, compiler, *provider, token, warmOnly, download.refreshFailure,
                                       false, decoderFinished, initial)
                    : loadNoaa(sources, compiler, cell, token, download.refreshFailure,
                               download.staged.get(), warmOnly, download.downloadedAlias, initial);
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
#ifdef CHART_API_BACKGROUND_PUBLICATION
                if (initial && initial->generation) {
                    publication->add(index);
                    return PreparationResult{.refreshFailure = std::move(download.refreshFailure), .staged = true};
                }
#endif
                return PreparationResult{.chart = std::move(chart), .warmed = warmOnly,
                                         .refreshFailure = std::move(download.refreshFailure)};
            } catch (const std::exception& failure) {
#ifdef CHART_API_BACKGROUND_PUBLICATION
                if (initial) {
                    const auto unstaged = publication->discard(index, cell, failure);
                    if (unstaged != BackgroundPublication::Unstaged::failed) {
                        return PreparationResult{.warmed = unstaged == BackgroundPublication::Unstaged::installed};
                    }
                }
#endif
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
#ifdef CHART_API_BACKGROUND_PUBLICATION
        if (publication) publication->deliver(published);
        if (result.staged) {
            reportRefresh(cell, result);
            downloads.advance(index);
            return true;
        }
#endif
        if (cancellation && cancellation->cancelled(cell)) {
            // The view moved away; its chart is no longer wanted.
            result = {};
        } else if (result.error && !memoryLimited(result.error) && !result.downloadFailed && !warmOnly && !sources.offline &&
            !sources.refresh && !retried[index]) {
            retried[index] = true;
            downloads.replace(index);
            return false;
        }
        reportRefresh(cell, result);
        deliver(downloads.originalIndex(index), std::move(result));
        downloads.advance(index);
        return true;
    });
#ifdef CHART_API_BACKGROUND_PUBLICATION
    if (publication) {
        batch.wait();
        publication->finish(published, stop);
        overtaken->keep(std::move(publication));
    }
#endif
}
} // namespace chart_loading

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
    return impl_->pool.submit(Priority::nearbyChart, [&, mounts = currentPacks()]() -> std::optional<Chart> {
        PackScope scope(mounts);
        if (stop.stop_requested()) return {};
        const auto head = compiler.inventory().active("installed", id, false);
        if (auto packed = packedChart(id)) {
            if (!head || !localGenerationAvailable(compiler.cacheDirectory(), *head)) {
                const auto* cell = remoteProviderCell(sources, id);
                const bool independent = independentOseaSource(sources, cell, stop);
                if (independent && packed->revision.providerFingerprint != cell->completeVersion() &&
                    packed->revision.providerFingerprint != cell->version()) return {};
                return loadPacked(compiler, *packed, stop, request, false, sources.offline && !independent);
            }
        }
        if (!head || head->generationManifest.empty()) return {};
        if (head->cell.provider == ChartProvider::openseamap || head->cell.provider == ChartProvider::cm93) {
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
        if ((provider && provider->installedOnly()) || packedChart(cell)) return true;
        const auto pack = remoteArchive(sources, cell);
        return fs::is_regular_file(pack) || (provider && provider->osea && cachedOseaSlice(pack, *provider, stop));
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
        }, cancellation, impl_->groupedPublication(), std::max(1U, sources.downloadJobs));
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
                                  !fs::exists(noaaIndex) && !hasNoaaPacks();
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
    LocalCharts local;
    if (!sources.localInputs.empty()) {
        local = findLocalCharts(sources.localInputs, sources.cacheDirectory, stop);
        for (const auto& error : local.errors) attempt([&] { throw std::runtime_error(error); });
    }
    const std::size_t total = cells.size() + local.sources.size() + sources.localCells.size();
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
                } catch (const std::exception& error) {
                    if (cell.starts_with("openseamap:"))
                        throw std::runtime_error(std::string(cell) + ": " + error.what());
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
    const auto& paths = local.sources;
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
