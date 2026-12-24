/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_inspection.hpp"

#include "charts/dataset_generation.hpp"
#include "enc/chart_observations.hpp"
#include "enc/osea.hpp"
#include "scheduler/worker_pool.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <utility>

namespace chart {
namespace {

constexpr std::size_t maxAssociationDepth = 8;
constexpr std::size_t resultBudget = 2 * 1024 * 1024;

struct InspectionWork {
    std::uint64_t request{};
    InspectionSelection selection;
    std::optional<InspectionCursor> page;
    std::chrono::steady_clock::time_point submitted{std::chrono::steady_clock::now()};
};

std::unique_ptr<OGRGeometry> decodeGeometry(const ChartFeature& feature) {
    if (feature.geometry.empty()) return {};
    OGRGeometry* raw{};
    if (OGRGeometryFactory::createFromWkb(feature.geometry.data(), nullptr, &raw, feature.geometry.size(),
                                         wkbVariantIso) != OGRERR_NONE) return {};
    return std::unique_ptr<OGRGeometry>(raw);
}

std::optional<InspectionSounding> storedSounding(const ChartFeature& feature, const OGRGeometry& geometry,
    const InspectionSounding& picked, std::stop_token stop) {
    // Portrayal stores float tile-local coordinates. Match the clicked anchor
    // and rounded display depth to the full precision observation in the model.
    constexpr double coordinateTolerance = 0.000003;
    std::optional<InspectionSounding> match;
    bool ambiguous{};
    const auto depthAttribute = chartNumber(chartAttribute(feature, {"DEPTH"}));
    const auto consider = [&](const OGRPoint& p, std::size_t index) {
        if (p.IsEmpty() || !std::isfinite(p.getX()) || !std::isfinite(p.getY()) || std::abs(p.getY()) > 90 ||
            std::abs(std::remainder(p.getX() - picked.position.longitude, 360.0)) >
            coordinateTolerance || std::abs(p.getY() - picked.position.latitude) > coordinateTolerance) return;
        const auto z = p.Is3D() && std::isfinite(p.getZ()) ? std::optional<double>{p.getZ()} : std::nullopt;
        // Basic portrayal can suppress a depth by quality or range while
        // retaining its point symbol. A 2D source can also expose DEPTH.
        // Match known plotted values to source evidence, and keep the raw Z
        // authoritative when both a Z coordinate and an attribute exist.
        const auto matches = [&](std::optional<double> value) {
            return value && static_cast<float>(*value) == static_cast<float>(*picked.encodedDepth);
        };
        if (picked.encodedDepth && !matches(z) && !matches(depthAttribute)) return;
        if (match) ambiguous = true;
        else match = InspectionSounding{{p.getX(), p.getY()}, z ? z : depthAttribute, index};
    };
    if (wkbFlatten(geometry.getGeometryType()) == wkbPoint) consider(*geometry.toPoint(), 0);
    if (wkbFlatten(geometry.getGeometryType()) == wkbMultiPoint) {
        const auto& points = *geometry.toMultiPoint();
        for (int i = 0; i < points.getNumGeometries() && !ambiguous && !stop.stop_requested(); ++i) {
            consider(*points.getGeometryRef(i), static_cast<std::size_t>(i));
        }
    }
    return ambiguous || stop.stop_requested() ? std::nullopt : match;
}

bool outline(const OGRGeometry& geometry, std::vector<std::vector<GeoPoint>>& paths,
             std::size_t& remaining, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (geometry.IsEmpty()) return true;
    const auto append = [&](std::vector<GeoPoint> points) {
        const auto valid = [](GeoPoint p) {
            return std::isfinite(p.longitude) && std::isfinite(p.latitude) && std::abs(p.latitude) <= 90;
        };
        if (points.empty() || points.size() > remaining || !std::ranges::all_of(points, valid)) return false;
        remaining -= points.size();
        paths.push_back(std::move(points));
        return true;
    };
    const auto line = [&](const OGRLineString& path) {
        if (static_cast<std::size_t>(path.getNumPoints()) > remaining) return false;
        std::vector<GeoPoint> points;
        points.reserve(static_cast<std::size_t>(path.getNumPoints()));
        for (int i = 0; i < path.getNumPoints(); ++i) points.push_back({path.getX(i), path.getY(i)});
        return append(std::move(points));
    };
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint:
        return append({{geometry.toPoint()->getX(), geometry.toPoint()->getY()}});
    case wkbLineString:
        return line(*geometry.toLineString());
    case wkbPolygon: {
        const auto& polygon = *geometry.toPolygon();
        if (!polygon.getExteriorRing() || !line(*polygon.getExteriorRing())) return false;
        for (int i = 0; i < polygon.getNumInteriorRings(); ++i) {
            if (!line(*polygon.getInteriorRing(i))) return false;
        }
        return true;
    }
    case wkbMultiPoint:
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        return std::ranges::all_of(*geometry.toGeometryCollection(), [&](const auto* part) {
            return outline(*part, paths, remaining, stop);
        });
    default:
        return false;
    }
}

} // namespace

struct FeatureInspector::State {
    State(std::shared_ptr<ResourceManager> resourceManager, Wake onWake, Report onReport, Describe prepareText)
        : resources(std::move(resourceManager)), wake(std::move(onWake)), report(std::move(onReport)),
          describe(std::move(prepareText)) {}

    template<class Callback>
    void invokeCallback(std::uint64_t request, Callback&& callback) {
        {
            const std::lock_guard lock(mutex);
            if (closed || request != current) return;
            ++callbacksInFlight;
        }
        try { callback(); } catch (...) {}
        {
            const std::lock_guard lock(mutex);
            if (--callbacksInFlight == 0) callbacksDrained.notify_all();
        }
    }

    void signal(std::uint64_t request) {
        if (wake) invokeCallback(request, wake);
    }

    void run() {
        while (true) {
            std::optional<InspectionWork> work;
            std::stop_source stop;
            {
                const std::lock_guard lock(mutex);
                if (!pending) {
                    scheduled = false;
                    return;
                }
                work = std::exchange(pending, std::nullopt);
                active = stop;
            }
            const std::stop_callback propagate(work->selection.stop, [&stop] { stop.request_stop(); });
            auto completed = inspect(*work, stop.get_token());
            if (!work->selection.preview && describe) {
                invokeCallback(work->request, [&] {
                    if (!stop.stop_requested()) preparePresentation(completed);
                });
            }
            auto result = std::make_shared<const InspectionResult>(std::move(completed));
            bool published{};
            {
                const std::lock_guard lock(mutex);
                active.reset();
                if (result->request == current && !closed && !pending) {
                    ready = result;
                    published = true;
                }
            }
            if (!published) continue;
            signal(work->request);
            if (!work->selection.preview && report) {
                invokeCallback(work->request, [&] {
                    if (!stop.stop_requested()) report(*result);
                });
            }
        }
    }

    InspectionResult inspect(const InspectionWork& work, std::stop_token stop) {
        const auto started = std::chrono::steady_clock::now();
        InspectionResult result;
        result.request = work.request;
        result.selection = work.selection;
        result.page = work.page;
        result.queuedFor = started - work.submitted;
        try {
            if (stop.stop_requested()) {
                result.status = InspectionStatus::cancelled;
                return result;
            }
            const auto budget = work.selection.preview ? 256 * 1024 : resultBudget;
            if (resources) {
                auto charge = resources->tryReserve(ResourceKind::query, budget);
                if (!charge) throw ResourcePressure("ENC inspection result budget");
                result.reservation = std::move(*charge);
            }
            const auto& generation = *work.selection.generation;
            if (!store || database != generation.featureDatabase()) {
                store.reset();
                database = generation.featureDatabase();
                store = std::make_unique<FeatureStore>(database, FeatureStore::Mode::readOnly,
                    FeatureStore::Options{.pageCacheKiB = 256, .resources = resources});
            }
            const auto ordinal = work.page ? work.page->ancestry.back() : work.selection.ordinal;
            const auto first = work.page ? std::optional{work.page->firstLink} : std::nullopt;
            auto stored = store->inspect(generation.version(), ordinal, first, budget, stop,
                InspectionLinkFilter::all, !work.selection.preview);
            if (!stored) {
                result.status = InspectionStatus::unavailable;
                result.error = "Displayed ENC record unavailable";
            } else {
                result.status = stored->limited ? InspectionStatus::partial : InspectionStatus::complete;
                result.dataset = std::move(stored->dataset);
                result.record = std::move(stored->record);
                result.datasetAttributesOmitted = stored->datasetAttributesOmitted;
                if (work.selection.preview) {
                    result.reservation.shrink(stored->bytesUsed + 4096);
                } else if (!work.page) {
                    const auto geometry = result.record ? decodeGeometry(result.record->feature) : nullptr;
                    if (work.selection.sounding) {
                        result.sounding = geometry ?
                            storedSounding(result.record->feature, *geometry, *work.selection.sounding, stop) : std::nullopt;
                        if (!result.sounding) {
                            result.soundingUnresolved = true;
                            result.status = InspectionStatus::partial;
                            result.sounding = work.selection.sounding;
                        }
                    } else if (geometry) {
                        std::size_t remaining = 384;
                        result.highlightLimited = !outline(*geometry, result.highlightPaths, remaining, stop);
                        if (result.highlightLimited) result.highlightPaths.clear();
                    }
                    result.next = InspectionCursor{{ordinal}, 0};
                    result.reservation.shrink(stored->bytesUsed + 20 * 1024);
                    readMetadata(result, generation.version(), ordinal, stop);
                } else {
                    result.reservation.shrink(stored->bytesUsed + 4096);
                    readAssociations(result, std::move(*stored), *work.page);
                }
                if (!work.selection.preview && result.dataset) readDocuments(result, generation, stop);
            }
        } catch (const ResourcePressure& error) {
            store.reset();
            result.status = InspectionStatus::deferred;
            result.resourcePressure = true;
            result.error = error.what();
        } catch (const std::exception& error) {
            result.status = InspectionStatus::failed;
            result.error = error.what();
        }
        if (stop.stop_requested()) {
            InspectionResult cancelled;
            cancelled.request = work.request;
            cancelled.selection = work.selection;
            cancelled.page = work.page;
            cancelled.status = InspectionStatus::cancelled;
            return cancelled;
        }
        result.workTime = std::chrono::steady_clock::now() - started;
        return result;
    }

    void preparePresentation(InspectionResult& result) const {
        try {
            if (resources) {
                auto charge = resources->tryReserve(ResourceKind::query, inspectionTextLimit * 3);
                if (!charge) throw ResourcePressure("ENC inspection presentation");
                result.presentationReservation = std::move(*charge);
            }
            result.presentation = describe(result);
            result.presentationReservation.shrink(result.presentation.capacity() + 1);
        } catch (const std::exception&) {
            result.presentationReservation.reset();
            result.resourcePressure = true;
            if (result.status == InspectionStatus::complete) result.status = InspectionStatus::partial;
        }
    }

    void readDocuments(InspectionResult& result, const DatasetGeneration& generation, std::stop_token stop) const {
        SupportingTextOptions options{.resources = resources, .language = result.selection.language};
        const auto read = [&](const ChartFeature& record, std::optional<SupportingTextResult>& output) {
            if (stop.stop_requested() || !hasSupportingTextReferences(record)) return;
            if (options.maxBytes == 0 || options.maxDocuments == 0) {
                result.supportingTextOmitted = true;
                return;
            }
            try {
                auto documents = readSupportingText(generation, result.dataset->metadata, record, options, stop);
                options.maxDocuments -= std::min(options.maxDocuments, documents.documents.size());
                for (const auto& document : documents.documents) {
                    options.maxBytes -= std::min(options.maxBytes, document.text.size());
                }
                output = std::move(documents);
            } catch (const ResourcePressure&) {
                result.supportingTextOmitted = true;
                result.resourcePressure = true;
            }
        };
        if (result.record) read(result.record->feature, result.supportingText);
        for (auto& information : result.information) read(information.record, information.supportingText);
        for (auto& association : result.associations) {
            if (association.record.target) read(association.record.target->feature, association.supportingText);
        }
        if (result.supportingTextOmitted && result.status == InspectionStatus::complete) {
            result.status = InspectionStatus::partial;
        }
    }

    void readMetadata(InspectionResult& result, const DatasetVersionRef& version, std::size_t ordinal,
                      std::stop_token stop) const {
        if (!result.dataset) return;
        const auto position = result.sounding ? result.sounding->position : result.selection.position;
        const auto longitude = std::remainder(position.longitude, 360.0);
        if (!std::isfinite(longitude) || !std::isfinite(position.latitude) || std::abs(position.latitude) > 90.0) {
            result.status = InspectionStatus::partial;
            return;
        }

        bool incomplete = !result.record || result.record->attributesOmitted || result.datasetAttributesOmitted ||
            result.soundingUnresolved;
        std::vector<ChartFeature> associated;
        std::size_t associatedBytes{};
        std::optional<ChartRecordKey> spatialRecord;
        const auto collect = [&](InspectionLink& link) {
            if (!link.target || link.target->attributesOmitted) incomplete = true;
            if (!link.target) return;
            auto& feature = link.target->feature;
            feature.geometry.clear();
            associated.push_back(std::move(feature));
        };
        const auto takeLinks = [&](std::size_t source, std::size_t bytes) {
            return store->inspect(version, source, 0, bytes, stop, InspectionLinkFilter::metadata);
        };
        constexpr std::size_t metadataWorkBytes = 256 * 1024;
        auto scratch = resources ? resources->tryReserve(ResourceKind::query, metadataWorkBytes)
                                 : std::optional{ResourceReservation{}};
        if (!scratch) {
            result.resourcePressure = true;
            incomplete = true;
        } else if (auto direct = takeLinks(ordinal, metadataWorkBytes)) {
            incomplete |= direct->limited || direct->nextLink.has_value();
            associatedBytes = direct->bytesUsed;
            InspectionLink* spatial = nullptr;
            std::size_t spatialCount{}, exactSpatialCount{};
            for (auto& link : direct->links) {
                if (link.link.kind != RecordKind::spatial) {
                    collect(link);
                    continue;
                }
                ++spatialCount;
                if (spatialCount == 1) spatial = &link;
                if (!link.target || !result.sounding) continue;
                const auto geometry = decodeGeometry(link.target->feature);
                if (geometry && storedSounding(link.target->feature, *geometry, *result.selection.sounding, stop)) {
                    spatial = &link;
                    ++exactSpatialCount;
                }
            }
            if (spatial && (spatialCount == 1 || exactSpatialCount == 1) && spatial->target) {
                const auto& feature = spatial->target->feature;
                spatialRecord = ChartRecordKey{feature.kind, feature.sourceId, feature.sourceType};
                const auto spatialOrdinal = *spatial->targetOrdinal;
                collect(*spatial);
                // S-101 Spatial Quality can be attached to the actual
                // spatial record instead of the geographic feature record.
                if (auto links = takeLinks(spatialOrdinal, metadataWorkBytes - direct->bytesUsed)) {
                    incomplete |= links->limited || links->nextLink.has_value();
                    associatedBytes += links->bytesUsed;
                    for (auto& link : links->links) {
                        if (link.link.kind == RecordKind::information) collect(link);
                    }
                }
            } else if (spatialCount != 0) {
                incomplete = true;
            }
        } else {
            incomplete = true;
        }

        MetadataQuery query{.feature = result.record ? &result.record->feature : nullptr,
                            .associated = associated, .spatialRecord = std::move(spatialRecord)};
        if (result.sounding) {
            if (result.selection.sounding->encodedDepth) query.depth = result.sounding->encodedDepth;
            query.soundingCoordinate = result.dataset->metadata.standard == EncStandard::s101;
        } else if (query.feature) {
            query.depth = chartNumber(chartAttribute(*query.feature, {"VALDCO", "valueOfDepthContour"}));
            const auto depth = chartNumber(chartAttribute(*query.feature, {"VALSOU", "valueOfSounding"}));
            const auto* quality = chartAttribute(*query.feature, {"QUASOU", "qualityOfVerticalMeasurement"});
            if (chartedHazardDepthKind(depth, quality ? &quality->value() : nullptr) == ChartedHazardDepth::leastDepth) {
                query.depth = depth;
            }
        }
        const SpatialMetadataResolver resolver(*store, *result.dataset,
            {longitude, position.latitude, longitude, position.latitude}, resources, stop);
        auto metadata = resolver.at({longitude, position.latitude}, query);
        metadata.incomplete |= incomplete;
        metadata.resourcePressure |= result.resourcePressure;
        result.resourcePressure |= metadata.resourcePressure;
        const auto bytes = spatialMetadataBytes(metadata);
        if (bytes <= resultBudget && result.reservation.tryGrow(bytes)) {
            result.metadata = std::move(metadata);
            if (result.metadata->incomplete) result.status = InspectionStatus::partial;
        } else {
            result.resourcePressure = true;
            result.status = InspectionStatus::partial;
        }
        if (!isNativeS101(result.dataset->metadata)) return;
        std::erase_if(associated, [](const ChartFeature& record) { return record.kind != RecordKind::information; });
        if (associated.empty()) return;
        if (!result.reservation.tryGrow(associatedBytes)) {
            result.resourcePressure = true;
            result.status = InspectionStatus::partial;
            return;
        }
        for (auto& record : associated) result.information.push_back({std::move(record), {}});
    }

    static void readAssociations(InspectionResult& result, StoredInspection stored, const InspectionCursor& cursor) {
        result.associations.reserve(stored.links.size());
        for (auto& link : stored.links) {
            InspectedAssociation item{std::move(link), {}, false, false, {}};
            if (!item.record.targetOrdinal) {
                result.status = InspectionStatus::partial;
            } else {
                const auto target = *item.record.targetOrdinal;
                item.cycle = std::ranges::find(cursor.ancestry, target) != cursor.ancestry.end();
                item.depthLimited = !item.cycle && cursor.ancestry.size() >= maxAssociationDepth;
                if (item.depthLimited) result.status = InspectionStatus::partial;
                if (!item.cycle && !item.depthLimited) {
                    item.children = cursor;
                    item.children->ancestry.push_back(target);
                    item.children->firstLink = 0;
                }
            }
            result.associations.push_back(std::move(item));
        }
        if (stored.nextLink) {
            result.next = cursor;
            result.next->firstLink = *stored.nextLink;
        }
    }

    std::shared_ptr<ResourceManager> resources;
    Wake wake;
    Report report;
    Describe describe;
    std::mutex mutex;
    std::condition_variable callbacksDrained;
    std::size_t callbacksInFlight{};
    std::optional<InspectionWork> pending;
    std::optional<std::stop_source> active;
    std::shared_ptr<const InspectionResult> ready;
    std::uint64_t current{};
    std::weak_ptr<const DatasetGeneration> generation;
    std::size_t ordinal{};
    bool scheduled{};
    bool closed{};
    // Accessed by the single scheduled query job.
    std::filesystem::path database;
    std::unique_ptr<FeatureStore> store;
};

FeatureInspector::FeatureInspector(WorkerPool& workers, std::shared_ptr<ResourceManager> resources,
    Wake wake, Report report, Describe describe)
    : workers_(workers), state_(std::make_shared<State>(std::move(resources), std::move(wake), std::move(report),
                                                        std::move(describe))) {}

FeatureInspector::~FeatureInspector() {
    std::optional<std::stop_source> active;
    {
        const std::lock_guard lock(state_->mutex);
        state_->closed = true;
        active = state_->active;
        state_->pending.reset();
        state_->ready.reset();
    }
    if (active) active->request_stop();
    std::unique_lock lock(state_->mutex);
    state_->callbacksDrained.wait(lock, [&] { return state_->callbacksInFlight == 0; });
}

std::uint64_t FeatureInspector::select(InspectionSelection selection) {
    if (!selection.generation) throw std::invalid_argument("Inspection requires a displayed dataset generation");
    std::uint64_t request{};
    std::optional<std::stop_source> active;
    {
        const std::lock_guard lock(state_->mutex);
        active = state_->active;
        state_->ready.reset();
        request = ++state_->current;
        state_->generation = selection.generation;
        state_->ordinal = selection.ordinal;
        state_->pending = InspectionWork{request, std::move(selection), {}};
    }
    if (active) active->request_stop();
    schedule();
    return request;
}

bool FeatureInspector::page(const InspectionResult& result, InspectionCursor cursor) {
    if (cursor.ancestry.empty() || cursor.ancestry.size() > maxAssociationDepth ||
        cursor.ancestry.front() != result.selection.ordinal) return false;
    {
        const std::lock_guard lock(state_->mutex);
        if (result.request != state_->current || result.selection.generation != state_->generation.lock() ||
            result.selection.ordinal != state_->ordinal || state_->pending || state_->active || state_->ready) return false;
        state_->pending = InspectionWork{result.request, result.selection, std::move(cursor)};
    }
    schedule();
    return true;
}

std::shared_ptr<const InspectionResult> FeatureInspector::take() {
    const std::lock_guard lock(state_->mutex);
    return std::exchange(state_->ready, {});
}

void FeatureInspector::cancel() {
    std::optional<std::stop_source> active;
    {
        const std::lock_guard lock(state_->mutex);
        ++state_->current;
        state_->generation.reset();
        active = state_->active;
        state_->pending.reset();
        state_->ready.reset();
    }
    if (active) active->request_stop();
}

void FeatureInspector::schedule() {
    const auto state = state_;
    std::unique_lock lock(state->mutex);
    if (state->scheduled || !state->pending) return;
    try {
        workers_.post(Priority::visibleChart, [state] { state->run(); });
        state->scheduled = true;
    } catch (const std::runtime_error& error) {
        auto result = std::make_shared<InspectionResult>();
        result->request = state->pending->request;
        result->selection = std::move(state->pending->selection);
        result->page = std::move(state->pending->page);
        result->status = InspectionStatus::deferred;
        result->error = error.what();
        const auto request = result->request;
        state->ready = std::move(result);
        state->pending.reset();
        lock.unlock();
        state->signal(request);
    }
}

} // namespace chart
