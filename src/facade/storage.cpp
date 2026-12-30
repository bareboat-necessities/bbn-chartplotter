#include "batch.hpp"
#include "charts/cache_pruning.hpp"
#include "enc/catalogue.hpp"
#include "facade/processing/commands.hpp"
#include "packs/noaa_agreement.hpp"
#include "packs/raster.hpp"
#include "packs/session.hpp"
#include "radius.hpp"
#include "runtime.hpp"
#include "scene.hpp"
#include "scheduler/worker_pool.hpp"
#include "storage_job.hpp"
#include <chart_api/chart/engine.hpp>
namespace chart_api::chart {
namespace {
namespace native = ::chart;
namespace cli = native::app::cli;
namespace fs = std::filesystem;
fs::path cache(const EngineOptions& o) {
    return o.storage.cacheDirectory.empty() ? native::defaultCacheDirectory() : o.storage.cacheDirectory;
}
template <class Work> Result<void> perform(std::stop_token stop, Work run) {
    auto cancel = [] { return Error{ErrorCode::cancelled, "Storage task was cancelled"}; };
    if (stop.stop_requested())
        return cancel();
    try {
        run();
        return {};
    } catch (const std::exception& e) {
        if (stop.stop_requested())
            return cancel();
        auto code = ErrorCode::storage;
        std::string_view message = e.what();
        auto system = dynamic_cast<const std::system_error*>(&e);
        if ((system && system->code() == std::errc::no_space_on_device) ||
            message.find("Not enough space") != message.npos)
            code = ErrorCode::insufficientSpace;
        else if (message == packs::noaaAgreement)
            code = ErrorCode::agreementRequired;
        else if (dynamic_cast<const std::invalid_argument*>(&e))
            code = ErrorCode::invalidArgument;
        else if (message.find("offline") != message.npos)
            code = ErrorCode::offline;
        else if (message.find("Unsupported") != message.npos || message.find("Outdated") != message.npos)
            code = ErrorCode::incompatiblePack;
        else if (message.find("checksum") != message.npos || message.find("digest") != message.npos)
            code = ErrorCode::corruptData;
        else if (message.find("HTTP") != message.npos || message.find("download") != message.npos)
            code = ErrorCode::network;
        return Error{code, e.what()};
    }
}

PackReport managePacks(const EngineOptions& settings, const PackRequest& request, std::stop_token token,
                       const std::function<void(double)>& progress, std::ostream* log = nullptr) {
    auto dir = cache(settings);
    auto root = settings.storage.packDirectory;
    if (root.empty())
        root = dir / "packs";
    packs::Session session{root, packs::raster, [&](const fs::path& media, bool offline, std::stop_token stop) {
                               auto catalogue = settings.storage.catalogue;
                               if (!media.empty() && fs::is_regular_file(media / packs::portrayalBundleName))
                                   catalogue = media / packs::portrayalBundleName;
                               native::prepareCatalogue(dir, catalogue, offline, stop);
                           }};
    session.activate = true;
    return packs::manage(session, request, settings.network.offline, token, progress, log);
}
} // namespace
Result<PackReport> Storage::processPacks(const PackRequest& request, std::stop_token stop, std::ostream& log) {
    native::PackScope scope(scene.mounts);
    PackReport result;
    auto status = perform(stop, [&] { result = managePacks(engine.options().snapshot(), request, stop, {}, &log); });
    if (!status)
        return status.error();
    return result;
}
std::string_view Storage::noaaAgreement() const {
    return packs::noaaAgreement;
}
Result<PackTask> Storage::packs(PackRequest request) {
    auto settings = engine.options().snapshot();
    auto job = std::make_shared<detail::StorageJob>();
    auto result = job->report = std::make_shared<PackReport>();
    auto action = request.action;
    job->action = action;
    job->preview = request.preview || action <= PackAction::check || action == PackAction::verify;
    job->download = !job->preview && (action == PackAction::install || action == PackAction::update);
    job->resumable = job->download || action == PackAction::installMedia;
    auto op = engine.schedule(
        [settings = std::move(settings), request = std::move(request), result,
         mounts = scene.mounts](std::stop_token token, const auto& progress) {
            native::PackScope scope(mounts);
            return perform(token, [&] { *result = managePacks(settings, request, token, progress); });
        },
        false, job);
    if (!op)
        return op.error();
    return PackTask(op.value(), result);
}
// Called on the existing engine worker. Enqueuing a nested operation and waiting
// here would deadlock the single-worker scheduler.
Result<void> Storage::prepareForRouting(EngineOptions settings, std::stop_token token) {
    JobRequest request;
    request.configuration = std::move(settings);
    request.prepareOnly = true;
    request.explicitProviders = !request.configuration.charts.automaticRegionalProviders;
    request.explicitShades = true;
    native::PackScope scope(scene.mounts);
    return perform(token, [&] {
        if (native::app::process(std::move(request), {}, token, [](double){}))
            throw std::runtime_error("Chart preparation failed");
    });
}
Result<Operation> Storage::submit(BatchOptions job) {
    JobRequest request;
    static_cast<BatchOptions&>(request) = std::move(job);
    request.configuration = engine.options().snapshot();
    request.explicitShades = true;
    request.explicitProviders = !request.configuration.charts.automaticRegionalProviders;
    return engine.submit(
        [request = std::move(request), mounts = scene.mounts](std::stop_token token, const auto& progress) mutable {
            native::PackScope scope(mounts);
            return perform(token, [&] {
                if (native::app::process(std::move(request), {}, token, progress))
                    throw std::runtime_error("Processing did not produce the requested data");
            });
        });
}
Result<PackTask> Storage::availablePacks() {
    return packs({PackAction::available});
}
Result<PackTask> Storage::installedPacks() {
    return packs({PackAction::installed});
}
Result<PackTask> Storage::checkForUpdates() {
    return packs({PackAction::check});
}
Result<PackTask> Storage::updatePacks() {
    PackRequest request;
    request.action = PackAction::update;
    request.allInstalled = true;
    return packs(std::move(request));
}
Result<PackTask> Storage::verifyPacks() {
    PackRequest request;
    request.action = PackAction::verify;
    request.allInstalled = true;
    return packs(std::move(request));
}
Result<PackTask> Storage::prunePacks() {
    PackRequest request;
    request.action = PackAction::prune;
    return packs(std::move(request));
}
Result<PackTask> Storage::packInfo(std::string id) {
    return packs({PackAction::info, {std::move(id)}});
}
Result<PackTask> Storage::installPack(std::string id) {
    return packs({PackAction::install, {std::move(id)}});
}
Result<PackTask> Storage::updatePack(std::string id) {
    return packs({PackAction::update, {std::move(id)}});
}
Result<PackTask> Storage::removePack(std::string id) {
    return packs({PackAction::remove, {std::move(id)}});
}
Result<PackTask> Storage::verifyPack(std::string id) {
    return packs({PackAction::verify, {std::move(id)}});
}
Result<CacheTask> Storage::run(StorageRequest request) {
    auto settings = engine.options().snapshot();
    auto job = std::make_shared<detail::StorageJob>();
    auto result = std::make_shared<CacheReport>();
    auto action = request.action;
    job->preview = action == Maintenance::cacheStatus;
    job->download = action == Maintenance::downloadRadius || action == Maintenance::downloadProvider;
    job->resumable = job->download;
    job->preparation = !job->download && action >= Maintenance::prepareCachedCharts;
    auto op = engine.schedule(
        [settings = std::move(settings), request = std::move(request), result,
         mounts = scene.mounts](std::stop_token token, const auto& progress) {
            native::PackScope scope(mounts);
            auto outcome = perform(token, [&] {
                const auto dir = cache(settings);
                fs::create_directories(dir);
                result->availableBytes = fs::space(dir).available;
                if (request.action == Maintenance::cacheStatus || request.action == Maintenance::trimCache) {
                    auto limit = request.action == Maintenance::trimCache
                                     ? std::uintmax_t(settings.storage.diskCacheMiB) << 20
                                     : std::numeric_limits<std::uintmax_t>::max();
                    auto report = native::trimChartCacheToBudget(dir, limit, token);
                    result->removedEntries = report.removed.entries;
                    result->removedBytes = report.removed.bytes;
                    result->retainedBytes = report.retainedBytes;
                    result->overBudget = report.retainedBytes > (std::uintmax_t(settings.storage.diskCacheMiB) << 20);
                    return;
                }
                if (request.action == Maintenance::pruneCache) {
                    auto pruned = native::pruneCache(dir);
                    result->removedEntries = pruned.entries;
                    result->removedBytes = pruned.bytes;
                    return;
                }
                if (request.action == Maintenance::prepareCatalogue) {
                    native::prepareCatalogue(dir, settings.storage.catalogue, settings.network.chartsOffline(), token);
                    return;
                }
                using native::app::SessionPurpose;
                const auto purpose = request.action == Maintenance::prepareCachedRelief ? SessionPurpose::cachedRelief
                                                                                        : SessionPurpose::display;
                auto options = native::app::sessionOptions(settings, {}, purpose);
                if (request.action == Maintenance::downloadProvider || request.action == Maintenance::downloadRadius) {
                    if (request.action == Maintenance::downloadRadius) {
                        if (!request.radius)
                            throw std::invalid_argument("Missing download radius");
                        const auto& r = *request.radius;
                        options.downloadRadius = native::app::radiusSelectionFor(r.center.longitude, r.center.latitude,
                                                                                 r.nauticalMiles, "Download");
                    } else {
                        using R = native::OseaRegion;
                        constexpr std::array regions{R::europe, R::europe, R::japan, R::australia};
                        options.downloadProviders.emplace_back(request.collection == PackCollection::noaa
                                                                   ? native::ChartProvider::noaa
                                                                   : native::ChartProvider::openseamap,
                                                               regions.at(unsigned(request.collection)));
                    }
                    cli::downloadCharts(options, token, progress);
                    return;
                }
                options.prepareCached = request.action == Maintenance::prepareCachedCharts;
                options.prepareCellList = request.cellList;
                if (options.prepareCached)
                    native::app::configureResources(options);
                native::WorkerPool pool(options.preparationJobs.value_or(0), options.sources.resources,
                                        native::WorkerPool::CountPolicy::headless);
                if (options.prepareCached)
                    cli::prepareCachedEnc(options, pool, token, progress);
                else if (options.prepareCachedRelief)
                    cli::prepareCachedRelief(options, pool, token, progress);
                else if (request.action == Maintenance::prepareLocalCharts)
                    cli::prepare(options, pool, token, progress);
                else
                    throw std::invalid_argument("Unexpected storage operation");
            });
            if (token.stop_requested())
                return Result<void>{Error{ErrorCode::cancelled, "Cancelled"}};
            return outcome;
        },
        false, job);
    if (!op)
        return op.error();
    return CacheTask(op.value(), result);
}
Result<CacheTask> Storage::prepareCachedCharts() {
    return run({Maintenance::prepareCachedCharts});
}
Result<CacheTask> Storage::prepareCachedRelief() {
    return run({Maintenance::prepareCachedRelief});
}
Result<CacheTask> Storage::prepareCatalogue() {
    return run({Maintenance::prepareCatalogue});
}
Result<CacheTask> Storage::cacheStatus() {
    return run({Maintenance::cacheStatus});
}
Result<CacheTask> Storage::pruneCache() {
    return run({Maintenance::pruneCache});
}
} // namespace chart_api::chart
