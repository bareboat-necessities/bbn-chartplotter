#pragma once
#include "operation.hpp"
#include "packs.hpp"
#include "processing.hpp"
#include <iosfwd>
#include <string_view>

namespace chart_api::chart {
class Engine;
enum class Maintenance {
    cacheStatus,
    pruneCache,
    trimCache,
    prepareCachedCharts,
    prepareCachedRelief,
    prepareCatalogue,
    downloadProvider,
    downloadRadius,
    prepareLocalCharts
};
struct StorageRequest {
    Maintenance action;
    PackCollection collection{};
    std::optional<Radius> radius;
    std::filesystem::path cellList;
};
struct CacheReport {
    std::uint64_t removedEntries{}, removedBytes{}, retainedBytes{}, availableBytes{};
    bool overBudget{};
};
template <class T> class StorageTask {
    friend class Storage;
    std::shared_ptr<T> data;
    StorageTask(Operation op, std::shared_ptr<T> p) : data(std::move(p)), operation(std::move(op)) {}

public:
    Operation operation;
    Result<std::shared_ptr<const T>> result() const {
        auto status = operation.result();
        if (!status)
            return status.error();
        return std::shared_ptr<const T>(data);
    }
};
using PackTask = StorageTask<PackReport>;
using CacheTask = StorageTask<CacheReport>;
struct DownloadStarted {
    OperationId id;
};
struct DownloadProgress {
    OperationId id;
    double fraction;
};
struct DownloadCompleted {
    Operation operation;
};
struct DownloadFailed {
    Operation operation;
};
struct PackInstalled {
    Operation operation;
    std::string id;
};
struct PackRemoved {
    Operation operation;
    std::string id;
};
struct PackUpdateAvailable {
    Operation operation;
    std::string id;
};
struct PackVerificationCompleted {
    Operation operation;
};
struct PreparationProgress {
    OperationId id;
    double fraction;
};
struct PreparationCompleted {
    Operation operation;
};
struct CacheChanged {
    Operation operation;
};
namespace detail {
struct StorageJob;
struct Scene;
} // namespace detail
class Storage {
    friend class Engine;
    friend class Routing;
    Result<void> prepareForRouting(EngineOptions, std::stop_token);
    Engine& engine;
    detail::Scene& scene;
    Storage(Engine& owner, detail::Scene& session) : engine(owner), scene(session) {}

public:
    std::string_view noaaAgreement() const;
    // Synchronous form for callers already on a worker. Use packs() on a UI thread.
    Result<PackReport> processPacks(const PackRequest&, std::stop_token, std::ostream& log);
    Result<PackTask> packs(PackRequest);
    // Run a headless import, catalogue, relief, station or preparation job
    // using this engine's configuration and pack mounts.
    Result<Operation> submit(BatchOptions);
    Result<PackTask> availablePacks();
    Result<PackTask> installedPacks();
    Result<PackTask> packInfo(std::string);
    Result<PackTask> installPack(std::string);
    Result<PackTask> verifyPack(std::string);
    Result<PackTask> updatePack(std::string);
    Result<PackTask> removePack(std::string);
    Result<PackTask> checkForUpdates();
    Result<PackTask> updatePacks();
    Result<PackTask> verifyPacks();
    Result<PackTask> prunePacks();
    Result<CacheTask> run(StorageRequest);
    Result<CacheTask> prepareCachedCharts();
    Result<CacheTask> prepareCachedRelief();
    Result<CacheTask> prepareCatalogue();
    Result<CacheTask> cacheStatus();
    Result<CacheTask> pruneCache();
};
} // namespace chart_api::chart
