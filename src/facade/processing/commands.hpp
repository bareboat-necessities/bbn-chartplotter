/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "facade/runtime/viewer_options.hpp"
#include <functional>
#include <stop_token>

namespace chart {

class WorkerPool;
struct CachePruneResult;
struct BasemapSourceProgress;

namespace app::cli {

extern const std::string_view usage;
Options resolve(chart_api::chart::JobRequest);
void prepare(const Options& options, WorkerPool& preparation, std::stop_token stop = {}, const std::function<void(double)>& reportProgress = {});
void downloadCharts(const Options& options, std::stop_token stop = {}, const std::function<void(double)>& reportProgress = {});
int runReliefCommand(const Options& options, std::stop_token stop, const std::function<void(double)>& notify);
void printBasemapStatus(const std::filesystem::path& cache);
void reportBasemapSourceProgress(const BasemapSourceProgress& progress);
void prepareBasemapSources(const Options& options, WorkerPool& preparation,
                           std::span<const BasemapSource> sources);
void prepareCachedEnc(const Options& options, WorkerPool& preparation, std::stop_token stop = {}, const std::function<void(double)>& reportProgress = {});
void prepareCachedRelief(const Options& options, WorkerPool& preparation, std::stop_token stop = {}, const std::function<void(double)>& reportProgress = {});
void reportPruned(const CachePruneResult& pruned);
void pruneDaily(const std::filesystem::path& cacheDirectory);

} // namespace app::cli
} // namespace chart
