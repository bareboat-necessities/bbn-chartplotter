/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"
#include "enc/basic_enc/symbols.hpp"

namespace chart {

namespace chart_loading {

std::optional<Chart> cachedChart(const fs::path& file, const ResourceManager* resources, std::stop_token stop,
                                const ChartMeshRequest& request, ResourceReservation* preparation, bool touch) {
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
        if (touch) markCacheEntryUsed(file);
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
                         std::stop_token stop, LabelLayout labels) {
    std::ostringstream key;
    key.imbue(std::locale::classic());
    key.precision(std::numeric_limits<double>::max_digits10);
    key << layoutDigest;
    // Formerly an absent override meant two shades for ordinary charts.
    // Separate the new defaults even when the catalogue itself is unchanged.
    key << ":depth-shading-v2";
    if (!layoutDigest.empty()) {
        key << ":bounded-pens-v2";
        if (labels == LabelLayout::harbor) key << ":chart-labels-v2";
    }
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
    settings.two_shades = options.two_shades.value_or(settings.two_shades);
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

ChartCompiler::ChartCompiler(WorkerPool& workers, const ChartSources& sources, std::stop_token stop,
              std::shared_ptr<const VectorPortrayal> portrayal)
    : workers_(workers), portrayal_(sources.portrayal), textLanguage_(sources.textLanguage), cacheDirectory_(fs::weakly_canonical(fs::absolute(sources.cacheDirectory))),
      resources_(sources.resources), inventory_(cacheDirectory_ / "chart-inventory.sqlite"),
      rasterCache_(cacheDirectory_, resources_.get(), &workers), vectorPortrayal_(std::move(portrayal)) {
    checkStop(stop);
}

void ChartCompiler::prepareVector(const ChartSources& sources, std::stop_token stop, bool parallelIndexReads,
                   ChartLoader::Purpose purpose) {
    checkStop(stop);
    auto vector = std::make_unique<VectorResources>();
    vector->bulkPreparation = purpose == ChartLoader::Purpose::preparation;
#ifdef CHART_API_HAS_FEATURE_DATABASE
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
    const bool bulk = purpose == ChartLoader::Purpose::preparation;
    if ((parallelIndexReads || !bulk) && resources_) {
        const auto budget = resources_->snapshot().budget;
        // Idle builds use the smaller in-memory portrayal buffer. Their
        // reservations still compete at optional priority and can spill.
        if (parallelIndexReads && budget.temporaryBytes >= (128ULL << 20)) {
            vector->scratchLimit = (bulk ? 28ULL : 12ULL) << 20;
        }
        if (budget.cpuBytes > budget.temporaryBytes &&
            budget.cpuBytes - budget.temporaryBytes >= (256ULL << 20)) {
            // Cells rewrite the same index pages. The viewer keeps fewer of
            // them, but still copies them from the WAL less often than by
            // default. Each copy is a random write on an SD card.
            writer.pageCacheKiB = (bulk ? 32 : 8) * 1024;
            if (!bulk) writer.checkpointPages = 4096;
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
#ifdef CHART_API_HAS_FEATURE_DATABASE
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

namespace {

// The atlas takes its bytes from the memory budget as long as a chart uses it.
std::shared_ptr<const SymbolAtlas> chargedAtlas(std::shared_ptr<const SymbolAtlas> atlas,
                                                const std::shared_ptr<ResourceManager>& resources) {
    if (!resources) return atlas;
    auto charge = resources->tryReserve(ResourceKind::atlas, atlas->rgba.capacity() + atlas->opacity.capacity() +
                                                                 atlas->palette.capacity() * sizeof(std::uint32_t));
    if (!charge) throw ChartMemoryLimit("symbol atlas");
    struct ManagedAtlas {
        ResourceReservation charge;
        std::shared_ptr<const SymbolAtlas> atlas;
    };
    const auto* result = atlas.get();
    auto managed = std::make_shared<ManagedAtlas>(ManagedAtlas{std::move(*charge), std::move(atlas)});
    return {std::move(managed), result};
}

// The process has the built-in symbols only once, so all compilers and charts
// of a memory budget share one charge.
std::shared_ptr<const SymbolAtlas> chargedBasicAtlas(const std::shared_ptr<ResourceManager>& resources) {
    const auto& atlas = BasicSymbols::get().atlas();
    if (!resources) return atlas;
    struct Charged {
        std::weak_ptr<ResourceManager> budget;
        std::weak_ptr<const SymbolAtlas> atlas;
    };
    static std::mutex mutex;
    static std::vector<Charged> known;
    const std::scoped_lock lock(mutex);
    std::erase_if(known, [](const Charged& entry) { return entry.budget.expired() || entry.atlas.expired(); });
    for (const auto& entry : known) {
        if (entry.budget.lock() != resources) continue;
        if (auto shared = entry.atlas.lock()) return shared;
    }
    auto result = chargedAtlas(atlas, resources);
    known.push_back({resources, result});
    return result;
}

} // namespace

void ChartCompiler::prepareVectorPortrayal(const ChartSources& sources, std::stop_token stop, ChartLoader::Purpose purpose) {
    auto portrayal = std::make_shared<VectorPortrayal>();
    try {
        portrayal->catalogue.emplace(sources.cacheDirectory, sources.catalogue, sources.portrayalOffline(),
                                     sources.portrayal.palette, stop, purpose == ChartLoader::Purpose::display);
    } catch (const std::exception& error) {
        if (stop.stop_requested() || !sources.catalogue.empty()) throw;
        const std::string message = std::string("IHO portrayal unavailable: ") + error.what() +
            "\nRun chartplotter --prepare-catalogue" + cacheDirectoryOption(sources.cacheDirectory) +
            " while online to get the S-101 symbols";
        if (!sources.allowBasicPortrayal) throw std::runtime_error(message);
        std::cerr << message << "\nDrawing simplified built-in symbols until then\n";
    }
    portrayal->atlas = portrayal->catalogue ? chargedAtlas(portrayal->catalogue->atlas(), resources_)
                                            : chargedBasicAtlas(resources_);
    checkStop(stop);
    vectorPortrayal_ = std::move(portrayal);
}

void ChartCompiler::updateSafety(const ChartSources& sources, std::stop_token stop, bool needsVector) {
    if (needsVector && (configuration_.empty() || portrayal_ != sources.portrayal)) {
        configuration_ = meshConfiguration(sources.portrayal, stop);
        portrayal_ = sources.portrayal;
    }
    portrayalRevision_ = sources.portrayalRevision;
}

std::string ChartCompiler::configurationFor(const fs::path& base, bool s101, std::stop_token stop) const {
    auto configuration = configuration_;
    if (portrayal_.safety_depth || portrayal_.safety_contour || portrayal_.two_shades) {
        const auto equivalent = implicitSafetyDefaults(settingsFor({}, base));
        if (equivalent != portrayal_) configuration = meshConfiguration(equivalent, stop);
    }
    // S-101 charts were once drawn from S-57 names. The language affects their text only.
    if (s101) configuration += ":native:text=" + textLanguage_;
    return configuration;
}

ResourceReservation ChartCompiler::bulkScratch(std::size_t bytes) const {
    if (bytes <= vector_->scratchLimit) {
        if (auto charge = resources_->tryReserve(ResourceKind::preparation, bytes)) return std::move(*charge);
    }
    return {};
}

std::size_t ChartCompiler::decoderBudget(std::size_t estimate, bool s101) const {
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

ResourceReservation ChartCompiler::reservePreparation(const fs::path& source, std::size_t bytes, std::stop_token stop) const {
    if (!resources_) return {};
    prep::Timer timer(prep::memory);
    auto work = resources_->reserve(ResourceKind::preparation, bytes, stop,
                                    currentJobPriority(), std::chrono::milliseconds(350));
    checkStop(stop);
    if (!work) throw ChartMemoryLimit(source.filename().string());
    return std::move(*work);
}

void ChartCompiler::retain(Chart& chart, const ChartMeshRequest& request) const {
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

std::optional<Chart> ChartCompiler::read(const fs::path& mesh, std::stop_token stop, const ChartMeshRequest& request,
                          ResourceReservation* preparation) const {
    auto result = cachedChart(mesh, resources_.get(), stop, request, preparation);
    if (result) display(*result);
    return result;
}

void ChartCompiler::display(Chart& chart) const {
    chart.atlas = vectorPortrayal_->atlas;
    if (!chart.tiles.empty() && chart.atlas && !chart.atlas->hasPixels()) {
        throw std::logic_error("A preparation loader cannot serve display geometry");
    }
}

Chart ChartCompiler::compileToCache(const fs::path& path, const ChartRecordSource& dataset, const fs::path& workspace,
                     const fs::path& mesh, const fs::path& areaPath, bool indexedRecords, std::stop_token stop,
                     bool preview) const {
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
    auto settings = settingsFor(portrayal_, path);
    settings.language = textLanguage_;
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

NativePortrayalOptions ChartCompiler::implicitSafetyDefaults(const PortrayalSettings& defaults) const {
    auto equivalent = portrayal_;
    if (equivalent.safety_depth == defaults.safety_depth) equivalent.safety_depth.reset();
    if (equivalent.safety_contour == defaults.safety_contour) equivalent.safety_contour.reset();
    if (equivalent.two_shades == defaults.two_shades) equivalent.two_shades.reset();
    return equivalent;
}

std::string ChartCompiler::meshConfiguration(const NativePortrayalOptions& portrayal, std::stop_token stop) const {
    const auto& catalogue = vectorPortrayal_->catalogue;
    auto configuration = catalogue ? portrayalKey(portrayal, catalogue->layoutDigest(), stop)
                                   : BasicSymbols::get().configuration();
    if (!catalogue && portrayal != NativePortrayalOptions{}) {
        configuration += '-' + portrayalKey(portrayal, {}, stop);
    }
    return configuration;
}

} // namespace chart_loading

} // namespace chart
