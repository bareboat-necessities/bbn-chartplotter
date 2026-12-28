/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"
#include "enc/s101_text.hpp"

namespace chart {

namespace chart_loading {

std::optional<Chart> prepareGeneration(const ChartCompiler& compiler, ChartProvider provider, std::string identity,
                                      const fs::path& origin, const fs::path& input, std::string member,
                                      std::optional<std::size_t> archiveIndex, std::string key,
                                      const std::optional<InventoryRevision>& installed, std::stop_token stop,
                                      const ChartMeshRequest& request, bool warmOnly , bool preserveActive ,
                                      const ProviderCell* advertised ,
                                      const std::function<void(std::size_t)>& decoderFinished ,
                                      InitialCell* initial) {
    // NOAA's stable cell ID is its inventory identity, while ZIP member paths
    // stay private to the source manifest.
    const InventoryGenerationKey lifecycle{"installed", identity, key};
    const auto needsPublication = !installed || installed->cell.fingerprint != key ||
                                  installed->generationManifest.empty();
    if (request.preparedOnly && needsPublication) return {};
    const auto baseName = member.empty() ? input.filename() : fs::path(member).filename();
    std::string configuration, configName;
    bool publishing = needsPublication && !preserveActive;
    // During a headless import this worker holds the cell lock through publication,
    // as does a group. Commit the lifecycle with the head instead of at every step.
    const bool batch = publishing && warmOnly && (request.verifyFrames || initial);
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
        const bool community = provider == ChartProvider::openseamap;
        const bool cm93 = provider == ChartProvider::cm93;
        const auto context = community ? oseaNormalization : cm93 ? cm93ConversionVersion() : std::string_view{};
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
        // S-101 charts are copied out of archives, so do not open an archive again for each cached chart.
        configuration = compiler.configurationFor(base, provider == ChartProvider::local && member.empty() && isS101Cell(base), stop);
        configName = CHART_CACHE_VERSION "/" + configuration;
        const auto selector = fingerprintSources({}, stop, context.empty() ? std::string_view(member) : context);
        // Polygon triangulation depends on normalized geometry and the cell
        // projection, independently of the active portrayal catalogue and safety profile.
        const auto areaGeometry = bundle / areaGeometryDirectory / "enc-areas-1" / (selector + ".sqlite");
        // InventoryStore persists generic path spelling. Use the same key
        // for feature rows and mesh record orders, even when the native path
        // contains backslashes and an inventory round trip returns slashes.
        const ChartIndex index{compiler, generation->version().source, featureMember, key, initial};
#ifdef CHART_API_HAS_FEATURE_DATABASE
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
        const auto family = community ? oseaMeshFamily : std::string_view("m");
        const auto selectMesh = [&](const std::optional<std::string>& committed) {
            if (!committed) throw std::runtime_error("Missing committed chart index for " + origin.string());
            mesh = bundle / preparedMeshDirectory / *committed / family / (digest + ".mesh");
            fs::create_directories(mesh.parent_path());
            // The private group has exclusive ownership until the rename.
            if (!deferred) meshLock.emplace(mesh.string() + ".lock", stop);
        };
        if (version) {
            selectMesh(version);
            if (needsPublication) index.retain();
        }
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
        // An online cell builds its mesh on this worker while the queued index
        // writer waits for the disk. A headless import uses a second worker.
        const bool headless = warmOnly && request.verifyFrames && provider != ChartProvider::openseamap;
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
            const bool s101 = !community && !cm93 && isS101Cell(base);
            const auto updates = s101 ? updateNumbers(base) : updateFiles(base);
            const auto estimate = cm93 ? cm93PreparationBytes(base) : driverPreparationBytes(base, updates, stop);
            workspaceBytes = std::min(preparationWorkspaceBytes, estimate);
            // The CM93 reader keeps the whole cell in memory, like the S-101 driver.
            const auto decoderBytes = dataset ? 0 : community ? oseaPreparationReservation(base, estimate, stop)
                                                               : compiler.decoderBudget(estimate, s101 || cm93);
            work = compiler.reservePreparation(base, std::max(workspaceBytes, decoderBytes), stop);
            if (ingesting) observe({IngestionState::running});
            workspace.emplace(bundle);
            if (!dataset && community) {
                recordBuffer = compiler.bulkScratch(recordBufferBytes);
                if (!recordBuffer.bytes()) recordBuffer = compiler.bulkScratch(4ULL << 20);
                prep::Timer decodeTimer(prep::decode);
                dataset = spoolOseaDataset(base, workspace->path(), stop, {}, nullptr, recordBuffer.bytes(),
                    advertised && advertised->osea ? advertised->osea->depthTile :
                    installed && installed->cell.fingerprint == key ?
                        oseaContextFromVersion(installed->providerFingerprint) : std::string{});
                // The queued writer owns a compact copy, so portrayal
                // never shares the spool cursor with a second worker.
                overlapIndex = needsIndex && !generation->featureDatabase().empty() && compiler.workers().size() > 1;
                work.shrink(workspaceBytes);
                if (decoderFinished) decoderFinished(workspaceBytes);
            }
            if (!dataset && cm93) {
                recordBuffer = compiler.bulkScratch(recordBufferBytes);
                if (!recordBuffer.bytes()) recordBuffer = compiler.bulkScratch(4ULL << 20);
                prep::Timer decodeTimer(prep::decode);
                dataset = spoolCm93Dataset(base, workspace->path(), stop, recordBuffer.bytes());
                work.shrink(workspaceBytes);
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
            // SQLite commits the staged index, which syncCommits covers below.
            // Opening and closing the database directly would release process locks.
            if (needsIndex && provider != ChartProvider::openseamap && compiler.workers().size() > 1) {
                overlapIndex = !headless || work.tryGrow(preparationWorkspaceBytes);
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
            if (!headless) {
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
#ifdef CHART_API_HAS_FEATURE_DATABASE
        // A background batch that is still publishing leaves commits unsynced.
        if (needsIndex && !publishing) compiler.featureStore()->syncCommits();
#endif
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
        auto issueDate = dataset ? datasetIssueDate(dataset->metadata) : installed->cell.issueDate;
        auto warning = dataset ? s101ChartWarning(dataset->metadata) : provider == ChartProvider::local ? installed->statusDetail : std::string{};
        std::optional<InventoryRevision> revision;
        // Preserve order and exclusions until activation. Keep common small
        // coverage sets inline and spill the rest outside the decoder workspace.
        std::shared_ptr<portrayal_sqlite::Database> coverage;
        std::vector<CoveragePolygon> inlineParts;
        std::size_t remainingCoverage = 16 * 1024;
        // A group activates its cells after a new view has stopped this batch.
        const auto coverageStop = initial ? std::stop_token{} : stop;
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
                        coverage = std::make_shared<portrayal_sqlite::Database>(scratch / "inventory-coverage", coverageStop,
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
            result.issueDate = std::move(issueDate);
            result.warning = std::move(warning);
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
                if (!cm93) result.usageBand = chartBandForScale(result.compilationScale);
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
            CoveragePartSource replayCoverage = [polygons = std::move(inlineParts), coverage = std::move(coverage), coverageStop]
                (const CoveragePartConsumer& consume) {
                for (const auto& part : polygons) consume(part.envelope, part.wkb, part.exclusion);
                if (!coverage) return;
                portrayal_sqlite::Statement parts(coverage->get(),
                    "SELECT west,south,east,north,wkb,excluded FROM part ORDER BY rowid");
                while (parts.next()) {
                    checkStop(coverageStop);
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
#ifdef CHART_API_HAS_FEATURE_DATABASE
            // Outside a batch only the shard directory is left to sync.
            if (syncWithLedger) compiler.featureStore()->syncCommits();
#endif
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

} // namespace chart_loading

} // namespace chart
