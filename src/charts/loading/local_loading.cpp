/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

namespace chart_loading {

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
                          bool warmOnly) {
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

} // namespace chart_loading

} // namespace chart
