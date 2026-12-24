/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

namespace chart_loading {

std::optional<std::string> ChartIndex::meshVersion() const {
#ifdef BBN_HAS_FEATURE_DATABASE
    const auto order = compiler.featureReader()->managedRecordOrder({source, member, fingerprint});
    if (!order) return std::nullopt;
    return preparedMeshOrder(CHART_CACHE_VERSION, *order);
#else
    return preparedOrderPrefix(CHART_CACHE_VERSION) + "unindexed";
#endif
}

bool ChartIndex::write(const ChartRecordSource& dataset, std::stop_token stop,
                         const std::function<void()>& work) const {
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

void ChartIndex::retain() const {
#ifdef BBN_HAS_FEATURE_DATABASE
    compiler.featureStore()->retainVersion({source, member, fingerprint});
#endif
}

std::optional<ChartRecordSource> ChartIndex::read(std::stop_token stop) const {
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

std::string inventoryKey(const fs::path& path, const std::string& member) {
    const auto source = path.generic_string();
    return std::to_string(source.size()) + ':' + source + member;
}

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

bool linkCachedArchive(const fs::path& file, const fs::path& output, const fs::path& cacheDirectory) {
    const auto relative = fs::absolute(file).lexically_normal().lexically_relative(
        fs::absolute(cacheDirectory).lexically_normal());
    if (relative.empty() || *relative.begin() == "..") return false;
    std::error_code error;
    if (fs::is_symlink(file, error) || error) return false;
    fs::create_hard_link(file, output, error);
    return !error;
}

bool currentOseaGeneration(const InventoryRevision& revision) {
#ifndef OSEA_GERMAN_SOUNDINGS
    if (revision.providerFingerprint.starts_with("points6-")) return false;
#endif
    return revision.generationManifest.parent_path().filename() == oseaMeshFamily;
}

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
    if (slice && files.size() == 1 && (slice->viewMask & osea::detailViews) == osea::detailViews) {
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
        if (slice && files.size() == 1 && linkOseaSource(file, output, generation, bundle, slice->viewMask, stop)) continue;
        // The staged pair belongs to one fingerprint. It cannot use the
        // geography-only sibling key. Link both immutable inputs directly.
        if (slice && files.size() == 2 && linkCachedArchive(file, output, compiler.cacheDirectory())) continue;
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

std::size_t oseaWriterBytes(const ChartCompiler& compiler, std::size_t decoderBytes, std::size_t largestGeometry) {
    // The viewer keeps one worker available for visible charts. With only
    // two workers, nearby prefetch would hold an extra workspace for an
    // index job that can only run serially.
    const unsigned required = currentJobPriority() == Priority::nearbyChart ? 3 : 2;
    const auto writer = preparationWorkspaceBytes + 2 * largestGeometry;
    return compiler.workers().size() >= required && preparationWorkspaceBytes + writer <= decoderBytes ? writer : 0;
}

} // namespace chart_loading

} // namespace chart
