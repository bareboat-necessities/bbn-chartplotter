/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "app/viewer_options.hpp"

namespace chart {

class WorkerPool;
struct CachePruneResult;
struct BasemapSourceProgress;

namespace app::cli {

extern const std::string_view usage;
Options parse(int argc, char** argv);
std::size_t sharedPhysicalBudget();
void prepare(const Options& options, WorkerPool& preparation);
void downloadCharts(const Options& options);
int runReliefCommand(const Options& options);
void printBasemapStatus(const std::filesystem::path& cache);
void reportBasemapSourceProgress(const BasemapSourceProgress& progress);
void prepareBasemapSources(const Options& options, WorkerPool& preparation,
                           std::span<const BasemapSource> sources);
void prepareCachedEnc(const Options& options, WorkerPool& preparation);
void prepareCachedRelief(const Options& options, WorkerPool& preparation);
void reportPruned(const CachePruneResult& pruned);
void pruneDaily(const std::filesystem::path& cacheDirectory);

} // namespace app::cli
} // namespace chart
