#include "charts/charts.hpp"
#include "charts/pack_roots.hpp"
#include "charts/supporting_text.hpp"
#include "enc/enc_signals.hpp"
#include "enc/s101_text.hpp"
#include "navigation/contexts.hpp"
#include "pin.hpp"
#include "routing/internal.hpp"
#include "cache/cache_lock.hpp"
#include "scheduler/worker_pool.hpp"
#include "scene.hpp"
#include <atomic>
#include <charconv>
#include <format>
#include <future>
#include <map>
#include <numbers>
#include <numeric>
namespace chart_api::chart {
namespace native = ::chart;
namespace hydro = native::hydro;
namespace nav = native::navigation;
namespace {
using Path = std::filesystem::path;
Path cache(const EngineOptions& o) {
    return o.storage.cacheDirectory.empty() ? native::defaultCacheDirectory() : o.storage.cacheDirectory;
}
Path database(const EngineOptions& o) {
    return o.storage.featureDatabase.empty() ? cache(o) / "features.sqlite" : o.storage.featureDatabase;
}
Error unavailable(std::string reason = "Data unavailable") {
    return {ErrorCode::unavailable, std::move(reason)};
}
Error invalid() {
    return {ErrorCode::invalidArgument, "Invalid query"};
}
Error cancelled() {
    return {ErrorCode::cancelled, "Query cancelled"};
}
GeoPosition geo(GeoPoint p) {
    return {p.latitude, p.longitude};
}
GeoPoint point(GeoPosition p) {
    if (!(std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180))
        throw std::invalid_argument("Invalid geographic position");
    return {p.longitude, p.latitude};
}
template <class T, class Fn> Result<T> guard(Fn fn) {
    try {
        return fn();
    } catch (const std::invalid_argument& e) {
        return Error{ErrorCode::invalidArgument, e.what()};
    } catch (const std::bad_alloc&) {
        return Error{ErrorCode::resourceLimit, "Query allocation failed"};
    } catch (const std::exception& e) {
        return unavailable(e.what());
    }
}
Source source(const native::StoredDatasetMetadata& d) {
    auto& v = d.version;
    auto& m = d.metadata;
    return {v.source,   v.member,        v.fingerprint, m.cell,       m.edition,         m.update,
            m.producer, m.horizontalCrs, m.depthDatum,  m.depthUnits, m.compilationScale};
}
FeatureId id(const native::FeatureSearchResult& s) {
    return {s.source, s.member, s.fingerprint, s.sourceId, s.sourceType, {}, {}};
}
DepthEvidence depth(const native::ChartedValue& v, std::span<const native::NavigationMetadataRegion> regions = {}) {
    DepthEvidence d{DepthKind(v.kind), v.value, v.upperValue, {}, v.datum, v.units, v.sourceAttribute, v.uncertain, {}, {}, {}};
    const bool localDatum = d.datum == "24" || d.datum == "31" || d.datum == "34" || d.datum == "35";
    // Resolve inherited quality at a sounding, or conservatively over every
    // part of the corridor intersecting an area, line or structure.
    auto include = [&](const native::SpatialMetadata& metadata) {
        using enum native::MetadataCategory;
        const bool overhead = d.kind == DepthKind::verticalClearance;
        auto accuracy = [&](native::MetadataCategory category, std::optional<double>& target) {
            const auto* field = metadata.find(category);
            if (!field) return;
            if (field->incomplete || field->ambiguous || !field->value()) {
                d.uncertain = true;
                return;
            }
            const auto encoded = native::attributeText(*field->value());
            double value{};
            auto end = encoded.data() + encoded.size();
            auto parsed = std::from_chars(encoded.data(), end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value) || value < 0) {
                d.uncertain = true;
                return;
            }
            target = std::max(target.value_or(0.), value);
        };
        accuracy(overhead ? clearanceAccuracy : verticalAccuracy, d.verticalAccuracyMeters);
        accuracy(horizontalAccuracy, d.horizontalAccuracyMeters);
        if (!localDatum) return;
        auto field = metadata.find(overhead ? clearanceDatum : soundingDatum);
        if (!field || !field->value() || field->observations.empty()) {
            d.uncertain = true;
            return;
        }
        const auto& origin = field->observations.front();
        const auto& g = metadata.generation;
        LocalDatumOrigin key{g.source, g.member, g.fingerprint, int(origin.method), origin.ordinal, {}, {}, {}};
        if (origin.record) {
            key.kind = int(origin.record->kind);
            key.sourceType = origin.record->sourceType;
            key.sourceId = origin.record->sourceId;
        } else if (origin.method != native::MetadataMethod::datasetDefault && !origin.ordinal) {
            d.uncertain = true;
        }
        if (d.localOrigin && *d.localOrigin != key) d.uncertain = true;
        d.localOrigin = std::move(key);
    };
    if (v.metadata) include(*v.metadata);
    for (const auto& region : regions) include(region.metadata);
    if (localDatum && !d.localOrigin) d.uncertain = true;
    if (v.position)
        d.position = geo(*v.position);
    return d;
}
// Charts write the height of a light in metres.
std::string lightCode(std::vector<native::FeatureAttribute> attributes, std::optional<double> heightMetres) {
    std::erase_if(attributes, [](const auto& a) { return a.code.text() == "height"; });
    if (heightMetres) attributes.emplace_back("height", std::round(*heightMetres * 10) / 10);
    return native::encLightCode(attributes);
}
Feature featureInfo(const native::ChartFeature& f, const native::StoredDatasetMetadata& d, FeatureId key) {
    Feature out;
    out.chart = source(d);
    out.id = std::move(key);
    out.id.sourceId = f.sourceId;
    out.id.type = f.sourceType.text();
    out.objectClass = f.type.text();
    out.geometryWkb = f.geometry;
    for (auto& a : f.attributes)
        out.attributes.push_back({a.code.text(), native::attributeText(a.value())});
    for (auto& a : f.sourceAttributes) {
        auto& entry = out.sourceAttributes.emplace_back(a.code.text(), native::attributeText(a.value()));
        if (entry.name == "osea:kind" && entry.value == "modeled")
            out.modeled = true;
    }
    for (auto& l : f.links)
        out.associations.push_back({l.targetLayer.text(), l.targetId, l.association.text(), l.role.text()});
    if (out.modeled)
        out.depths.push_back({DepthKind::modeled, {}, {}, {}, out.chart.datum, out.chart.units, "osea:kind", true, {}, {}, {}});
    return out;
}
// What people read: the name, the light, the attributes in words and the depths.
void explain(Feature& out, native::ChartFeature f, const native::DatasetMetadata& chart, std::string_view language) {
    native::restoreLightGroup(f);
    out.name = native::preferredText(native::languageTexts(f.attributes, "featureName", "name"), language);
    for (const auto* code : {"OBJNAM", "NOBJNM"})
        if (const auto* name = native::featureAttribute(f.sourceAttributes, code); name && out.name.empty())
            out.name = native::attributeText(*name);
    if (out.objectClass.starts_with("Light"))
        out.light = lightCode(f.attributes, native::chartMetres(native::featureAttribute(f.attributes, "height"), chart.elevationUnits));
    for (const auto& line : native::describeRecord(f.attributes, language))
        out.description += (out.description.empty() ? "" : "\n") + line;
    if (out.modeled) return;
    native::FeatureSearchResult type;
    type.type = out.objectClass;
    type.sourceType = out.id.type;
    for (auto& value : native::chartedValues(type, f)) {
        // Another datum may apply to a part of the chart. depthAt looks into that.
        const bool clearance = value.kind == native::ChartedValueKind::verticalClearance;
        // Inland elevation references do not say from where a bridge clearance counts.
        value.datum = !clearance ? chart.depthDatum : native::isInlandEnc(chart) ? "" : chart.elevationDatum;
        value.units = clearance ? chart.elevationUnits : chart.depthUnits;
        out.depths.push_back(depth(value));
    }
}
Station station(const hydro::Station& s) {
    static constexpr std::array names{"NOAA", "Canada IWLS", "XTide", "Norway"};
    return {s.id,
            s.name,
            geo(s.position),
            Product(s.product),
            s.bin,
            s.depthMetres,
            s.subordinate,
            s.distance,
            s.bearing,
            s.reference,
            names.at(unsigned(s.provider))};
}
Sample sampleValue(hydro::Sample s) {
    return {s.utc, s.value, s.north};
}
Prediction prediction(const hydro::Series& series, hydro::Time when, bool history) {
    Prediction out;
    out.station = station(series.station);
    out.harmonic = series.kind == hydro::Kind::harmonic;
    out.observation = series.kind == hydro::Kind::observation;
    if (history)
        for (auto& s : series.samples)
            out.samples.push_back(sampleValue(s));
    if (auto s = series.at(when)) {
        out.atTime = sampleValue(*s);
        if (series.station.product == hydro::Product::current) {
            out.speedMetersPerSecond = std::hypot(s->value, s->north);
            if (*out.speedMetersPerSecond > 0.025)
                out.directionTrue = std::fmod(360 + std::atan2(s->value, s->north) * 180 / std::numbers::pi, 360.);
        }
    }
    if (auto tide = hydro::tide(series, when)) {
        if (tide->nextHigh)
            out.nextHigh = sampleValue(*tide->nextHigh);
        if (tide->nextLow)
            out.nextLow = sampleValue(*tide->nextLow);
    }
    return out;
}
hydro::Request request(const EngineOptions& o, GeoPosition p, Product product) {
    return {hydro::Product(product),          point(p), o.hydro.days, o.network.chartsOffline(), 4, 50000,
            hydro::Provider(o.hydro.provider)};
}
Result<Station> nearest(const EngineOptions& o, GeoPosition p, Product product) {
    return guard<Station>([&]() -> Result<Station> {
        auto list = hydro::StationIndex(cache(o)).nearby(request(o, p, product));
        if (list.empty())
            return unavailable("No station within 50 km");
        return station(*std::ranges::min_element(list, {}, &hydro::Station::distance));
    });
}
Result<Prediction> forecast(const EngineOptions& o, GeoPosition p, UtcTime when, Product product,
                            std::stop_token stop) {
    return guard<Prediction>([&]() -> Result<Prediction> {
        if (stop.stop_requested())
            return cancelled();
        auto result = hydro::prepare(cache(o), request(o, p, product), stop);
        if (stop.stop_requested())
            return cancelled();
        if (result.stations.empty())
            return unavailable("No station data");
        auto chosen =
            std::ranges::min_element(result.stations, {}, [](auto& series) { return series.station.distance; });
        return prediction(*chosen, std::chrono::floor<std::chrono::seconds>(when), true);
    });
}
} // namespace
// Revisions are comparable only on the connection that observed them.
// Installed pack revisions are immutable and replaced via registry activation.
struct detail::EvidenceRevision {
    std::weak_ptr<native::pack_roots_detail::Registry> registry;
    std::size_t generation{};
    std::vector<Path> packs;
    Path local;
    std::weak_ptr<native::FeatureStore> connection;
    std::optional<native::FeatureStore::Revision> revision;
};
bool Queries::current(const std::shared_ptr<const detail::EvidenceRevision>& token) const try {
    if (!token || token->registry.lock()!=scene.mounts) return false;
    native::PackScope scope(scene.mounts);
    if (token->generation!=native::packGeneration()) return false;
    if (token->local.empty()) return true;
    if (token->local!=database(scene.options.snapshot()) ||
        std::filesystem::exists(token->local)!=token->revision.has_value()) return false;
    if (!token->revision) return true;
    auto connection=token->connection.lock();
    return connection && connection->revision()==*token->revision;
} catch (const std::exception&) {
    return false;
}
struct detail::QueryState {
    std::mutex mutex;
    std::shared_ptr<native::FeatureStore> store;
    Path path;
    std::shared_ptr<const hydro::Scene> painted;
    bool tideLayer{}, currentLayer{};
    unsigned markers{};
    void draw(detail::Scene& s, std::shared_ptr<const hydro::Scene> latest) {
        auto tides = s.requested[unsigned(Layer::tides)];
        auto currents = s.requested[unsigned(Layer::currents)];
        if (!s.surface) {
            painted.reset();
            markers = 0;
            return;
        }
        if (s.stats.presented && painted == latest && tides == tideLayer && currents == currentLayer &&
            (!s.stationDeadline || detail::Clock::now() < *s.stationDeadline))
            return;
        s.stationDeadline.reset();
        OverlayBatch batch;
        constexpr OverlayId first = 1ULL << 60;
        auto when = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        auto draw = [&](const hydro::Report& report, bool current) {
            auto before = batch.upsert.size();
            for (auto& series : report.stations) {
                if (auto sample = series.at(when)) {
                    auto p = series.station.position;
                    auto speed = std::hypot(sample->value, sample->north);
                    auto color = current ? 0xff5eacfcU : 0xffdcc625U;
                    auto label = current ? std::format("{:.1f} m/s", speed) : std::format("{:.2f} m", sample->value);
                    auto symbol =
                        current && speed > .025
                            ? OverlaySymbol{p, std::atan2(sample->value, sample->north) * 180 / std::numbers::pi}
                            : OverlaySymbol{p, 0, OverlayGlyph::diamond};
                    batch.upsert.push_back({first + batch.upsert.size(),
                                            symbol,
                                            {0xff221912U, color, 1, 16},
                                            {.pickable = false, .zOrder = 80}});
                    batch.upsert.push_back({first + batch.upsert.size(),
                                            OverlayText{p, std::move(label), {0, 16}},
                                            {color, 0xff221912U, 1, 12},
                                            {.pickable = false, .zOrder = 81, .collision = OverlayCollision::avoid}});
                }
            }
            return before != batch.upsert.size();
        };
        auto tide = latest && tides && draw(latest->tides, false);
        auto current = latest && currents && draw(latest->currents, true);
        auto count = unsigned(batch.upsert.size());
        for (auto i = count; i < markers; ++i)
            batch.remove.push_back(first + i);
        if (count || markers) {
            s.surface->apply(s, std::move(batch));
            s.invalidate();
        }
        s.available[unsigned(Layer::tides)] = tide;
        s.available[unsigned(Layer::currents)] = current;
        markers = count;
        tideLayer = tides;
        currentLayer = currents;
        painted = std::move(latest);
        if (painted)
            s.stationDeadline = detail::Clock::now() + std::chrono::minutes(1);
    }

    std::shared_ptr<nav::Contexts> contexts;
    std::unique_ptr<hydro::Worker> water;
    std::array<nav::Utc, 3> sampled{};
    std::shared_ptr<native::FeatureStore> open(const EngineOptions& o) {
        return open(database(o));
    }
    std::shared_ptr<native::FeatureStore> open(const Path& db) {
        std::lock_guard lock(mutex);
        if (!store || db != path) {
            store = std::make_shared<native::FeatureStore>(db, native::FeatureStore::Mode::readOnly);
            path = db;
        }
        return store;
    }
};
Queries::Queries(detail::Scene& s) : scene(s) {
    s.queryState = std::make_shared<detail::QueryState>();
}
Result<Operation> Queries::submit(Work work) {
    return scene.engine->schedule(std::move(work), true);
}
Result<PickResult> Queries::pick(Pixel p, double tolerance) {
    if (!scene.surface)
        return Error{ErrorCode::invalidState, "No attached surface"};
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !(tolerance >= 0 && std::isfinite(tolerance)))
        return invalid();
    auto r = scene.surface->features(scene.local(p), tolerance);
    if (!r.features.empty())
        scene.bus->publish(FeaturePicked{r.features.front()});
    return r;
}
// Keep the matching revision available for feature(id), without keeping every
// search shard open for the lifetime of the results.
struct detail::ObjectPack {
    Path file;
    native::CacheLock lease;
    ObjectPack(const Path& path, std::stop_token stop)
        : file(path), lease(path.parent_path() += ".lease", stop, LOCK_SH) {}
    std::shared_ptr<native::FeatureStore> open() const {
        native::FeatureStore::Options options{.pageCacheKiB = 512, .inventory = file.parent_path() / "chart-inventory.sqlite"};
        return std::make_shared<native::FeatureStore>(file, native::FeatureStore::Mode::readOnly, options);
    }
};
Result<Feature> Queries::feature(const FeatureId& key, std::stop_token stop) const {
    return guard<Feature>([&]() -> Result<Feature> {
        if (stop.stop_requested())
            return cancelled();
        auto settings = scene.options.snapshot();
        native::DatasetVersionRef version{key.source, key.member, key.fingerprint};
        // Ordinals are local to the generation that was actually drawn. A
        // prepared chart can have its own store even in a mixed quilt.
        auto db = key.lease ? key.lease->evidence : nullptr;
        if (key.lease && key.lease->pack)
            db = key.lease->pack->open();
        if (!db) {
            if (key.lease && (!key.lease->generation || key.lease->generation->version() != version))
                return invalid();
            db = scene.queryState->open(key.lease ? key.lease->generation->featureDatabase() : database(settings));
        }
        auto metadata = db->metadata(version);
        if (!metadata)
            return unavailable();
        auto f = key.ordinal ? db->recordAtOrdinal(version, *key.ordinal)
                             : db->record(version, {native::RecordKind::feature, key.sourceId, key.type});
        if (!f)
            return unavailable();
        auto out = featureInfo(*f, *metadata, key);
        explain(out, *f, metadata->metadata, settings.portrayal.language);
        if (key.lease && key.lease->generation && native::hasSupportingTextReferences(*f)) {
            auto docs = native::readSupportingText(*key.lease->generation, metadata->metadata, *f,
                                                   {.language = settings.portrayal.language}, stop);
            for (auto& d : docs.documents)
                out.supportingText.push_back({d.reference, d.text});
        }
        if (stop.stop_requested())
            return cancelled();
        return out;
    });
}
Result<std::vector<FeatureSummary>> Queries::search(const SearchRequest& request) const {
    return guard<std::vector<FeatureSummary>>([&] {
        native::FeatureSearch search{request.text, request.objectClass, {}, request.limit};
        if (auto b = request.bounds)
            search.extent = native::FeatureQueryExtent{b->west, b->south, b->east, b->north};
        auto list = scene.queryState->open(scene.options.snapshot())->search(search);
        std::vector<FeatureSummary> output;
        for (auto& s : list) {
            auto& entry = output.emplace_back(id(s), s.cell, s.type, s.name, std::nullopt);
            if (auto b = s.extent)
                entry.bounds = GeoBounds{b->west, b->south, b->east, b->north};
        }
        return output;
    });
}
std::vector<ObjectKind> objectKinds(ObjectCategory category) {
    constexpr auto facility = "categoryOfSmallCraftFacility", harbour = "categoryOfHarbourFacility";
    switch (category) {
    case ObjectCategory::marinas:
        return {{"HarbourFacility", harbour, {"4", "5", "14"}}, {"SmallCraftFacility", facility, {"1", "2", "26"}}};
    case ObjectCategory::anchorages:
        return {{"AnchorageArea"}, {"AnchorBerth"}};
    case ObjectCategory::moorings:
        return {{"MooringBuoy"}, {"MooringArea"}, {"InstallationBuoy"}, {"osea:Mooring"}};
    case ObjectCategory::fuel:
        return {{"SmallCraftFacility", facility, {"13"}}, {"osea:FuelLocation"}};
    case ObjectCategory::services:
        return {{"SmallCraftFacility"}, {"HarbourFacility", harbour, {"9", "14"}}, {"osea:CrewService"}};
    case ObjectCategory::slipways:
        return {{"SmallCraftFacility", facility, {"28"}},
                {"ShorelineConstruction", "categoryOfShorelineConstruction", {"12", "13"}}};
    case ObjectCategory::locks:
        return {{"LockBasin"}, {"LockBasinPart"}, {"Gate", "categoryOfGate", {"4"}}};
    case ObjectCategory::bridges:
        return {{"Bridge"}, {"SpanFixed"}, {"SpanOpening"}, {"Landmark", "categoryOfLandmark", {"26"}}};
    case ObjectCategory::lights:
        return {{"LightAllAround"}, {"LightSectored"}, {"LightAirObstruction"}, {"LightFogDetector"},
                {"LightVessel"}, {"LightFloat"}};
    case ObjectCategory::buoys:
        return {{"LateralBuoy"}, {"CardinalBuoy"}, {"IsolatedDangerBuoy"}, {"SafeWaterBuoy"},
                {"SpecialPurposeGeneralBuoy"}, {"EmergencyWreckMarkingBuoy"}, {"LateralBeacon"},
                {"CardinalBeacon"}, {"IsolatedDangerBeacon"}, {"SafeWaterBeacon"}, {"SpecialPurposeGeneralBeacon"}};
    case ObjectCategory::hazards:
        return {{"Wreck"}, {"UnderwaterAwashRock"}, {"Obstruction"}, {"FoulGround"}, {"osea:CoastalRock"},
                {"osea:Shoal"}};
    case ObjectCategory::rescue:
        return {{"RescueStation"}, {"CoastGuardStation"}, {"osea:SafetyEquipment"}};
    }
    return {};
}
Result<QueryTask<FoundObjects>> Queries::findObjectsAsync(ObjectRequest request) {
    return async<FoundObjects>([request = std::move(request)](const Queries& queries, std::stop_token stop) {
        return queries.findObjects(request, stop);
    });
}
Result<FoundObjects> Queries::findObjects(const ObjectRequest& request, std::stop_token stop) const {
    if (!request.limit || request.limit > 1000 || (request.name.empty() && request.kinds.empty()) ||
        (request.radiusMeters && (!std::isfinite(*request.radiusMeters) || *request.radiusMeters <= 0)))
        return invalid();
    auto result = guard<FoundObjects>([&]() -> Result<FoundObjects> {
        const auto [longitude, latitude] = point(request.near);
        native::ObjectSearch search{request.name, {}, longitude, latitude, request.radiusMeters, 0};
        for (const auto& kind : request.kinds) search.kinds.push_back({kind.objectClass, kind.attribute, kind.values});
        const native::PackScope scope(scene.mounts);
        const auto settings = scene.options.snapshot();
        const auto local = database(settings);
        std::vector<Path> databases;
        if (std::filesystem::is_regular_file(local)) databases.push_back(local);
        else if (!settings.storage.featureDatabase.empty()) return unavailable("Configured feature database is missing");
        for (const auto& root : native::vectorPackRoots()) {
            if (request.radiusMeters) {
                const double lat = *request.radiusMeters / 110000, narrow = std::cos(latitude * std::numbers::pi / 180);
                const double lon = lat < 60 * narrow ? lat / narrow * 1.2 : 180;
                if (!native::packIntersects(root, longitude - lon, latitude - lat, longitude + lon, latitude + lat)) continue;
            }
            if (root / "features.sqlite" != local) databases.push_back(root / "features.sqlite");
        }
        if (databases.empty()) return unavailable("No charts to search");

        std::vector<std::shared_ptr<detail::Pin>> origins(databases.size());
        const auto look = [&](std::size_t index) {
            const native::PackScope inner(scene.mounts);
            auto& origin = origins[index];
            if (!origin) {
                auto pin = std::make_shared<detail::Pin>();
                if (databases[index] == local)
                    pin->evidence = scene.queryState->open(settings);
                else
                    pin->pack = std::make_shared<detail::ObjectPack>(databases[index], stop);
                origin = std::move(pin);
            }
            auto store = origin->pack ? origin->pack->open() : origin->evidence;
            auto matches = store->objects(search, stop);
            if (matches.list.empty())
                origin.reset();
            for (auto& match : matches.list)
                match.storeIndex = index;
            return matches;
        };
        std::vector<std::optional<native::ObjectMatches>> found(databases.size());
        std::vector<std::size_t> open(databases.size());
        std::iota(open.begin(), open.end(), 0);
        FoundObjects output;
        native::ObjectMatches all;
        // Neighbouring charts repeat what they share. Where that leaves too few objects, read on.
        for (search.limit = request.limit * 3 + 20;; search.limit *= 4) {
            std::atomic_size_t next{};
            const auto work = [&] {
                for (std::size_t i; !stop.stop_requested() && (i = next++) < open.size();) {
                    auto& part = found[open[i]];
                    part.reset();
                    try {
                        part = look(open[i]);
                    } catch (const std::invalid_argument&) {
                        throw;
                    } catch (const std::exception&) {
                        // One damaged chart must not hide what the others know.
                    }
                }
            };
            {
                // Each database already reads its own shards side by side.
                std::vector<std::future<void>> helpers;
                for (std::size_t i = 1; i < std::min<std::size_t>(open.size(), 3); ++i)
                    helpers.push_back(std::async(std::launch::async, work));
                work();
                for (auto& helper : helpers) helper.get();
            }
            if (stop.stop_requested()) return cancelled();

            all = native::mergeObjects(found);
            all.more = false;
            all = native::uniqueObjects(std::move(all), request.limit);
            open.clear();
            for (std::size_t i = 0; i < found.size(); ++i)
                if (found[i] && found[i]->more) open.push_back(i);
            if (all.more || open.empty()) break;
        }
        if (std::ranges::none_of(found, [](const auto& part) { return part.has_value(); }))
            return unavailable("The charts could not be read");
        output.incomplete = std::ranges::any_of(found, [](const auto& part) { return !part; });
        output.more = all.more;
        for (auto& match : all.list) {
            auto& s = match.feature;
            auto& entry = output.objects.emplace_back();
            entry.feature = {id(s), s.cell, s.type, s.name, std::nullopt};
            entry.feature.id.lease = origins[match.storeIndex];
            if (auto b = s.extent) entry.feature.bounds = GeoBounds{b->west, b->south, b->east, b->north};
            entry.otherName = std::move(match.otherName);
            entry.clearanceMeters = match.clearanceMetres;
            entry.depthMeters = match.depthMetres;
            if (s.type.starts_with("Light")) entry.light = lightCode(match.attributes, match.heightMetres);
            for (auto& a : match.attributes)
                entry.attributes.push_back({a.code.text(), native::attributeText(a.value())});
            entry.position = {match.latitude, match.longitude};
            entry.distanceMeters = match.distanceMetres;
            entry.bearingTrue = match.bearing;
            entry.scale = match.compilationScale;
        }
        return output;
    });
    if (!result && stop.stop_requested()) return cancelled();
    return result;
}
namespace {
using Kind = native::NavigationQueryKind;
using Subset = native::NavigationSubset;
// The local database and that of every installed vector pack, in this order.
// Raster packs hold scanned sheets, which have no features to plan with.
struct RoutingStores {
    Path local;
    std::vector<Path> roots;
    bool hasLocal{};
    std::vector<std::shared_ptr<native::FeatureStore>> list;
    std::map<const native::FeatureStore *, Path> packedAt{};
};
Result<RoutingStores> routingStores(detail::Scene &scene, RoutingDataPolicy policy) {
    const auto settings = scene.options.snapshot();
    const bool installedOnly = policy == RoutingDataPolicy::installedOnly;
    RoutingStores out{database(settings), native::vectorPackRoots(), false, {}};
    out.hasLocal = !installedOnly && std::filesystem::exists(out.local);
    if (out.hasLocal)
        out.list.push_back(scene.queryState->open(out.local));
    if (!installedOnly && !settings.storage.featureDatabase.empty() && !std::filesystem::is_regular_file(out.local))
        return unavailable("Configured feature database is missing");
    for (const auto &root : out.roots) {
        auto file = root / "features.sqlite";
        if (!std::filesystem::is_regular_file(file))
            return unavailable("Installed chart pack is missing features.sqlite: " + root.string());
        if (file != out.local || installedOnly) {
            out.list.push_back(std::make_shared<native::FeatureStore>(file, native::FeatureStore::Mode::readOnly));
            out.packedAt.emplace(out.list.back().get(), root);
        }
    }
    return out;
}
void addRoles(Feature &entry, const native::NavigationMatch &match) {
    using enum native::NavigationFeatureRole;
    auto has = [&](auto role) { return std::ranges::find(match.roles, role) != match.roles.end(); };
    entry.barrier = has(land) || has(underwaterDanger) || has(prohibitedArea);
    entry.restricted = has(restrictedArea) || has(trafficSeparation);
    entry.overhead = has(overhead);
    if (!entry.modeled)
        for (const auto &v : match.chartedValues)
            entry.depths.push_back(depth(v, match.metadataRegions));
}
} // namespace
// Share the routing source selection with proposal generation. Only the
// full survey below can produce evidence or stamp an accepted revision.
Result<routing::Stores> routing::planningStores(Queries &q, RoutingDataPolicy policy) {
    return guard<Stores>([&]() -> Result<Stores> {
        auto &scene = detail::Scene::from(q);
        native::PackScope scope(scene.mounts);
        auto opened = routingStores(scene, policy);
        if (!opened)
            return opened.error();
        return std::move(opened.value().list);
    });
}
namespace {
Result<Observations> survey(detail::Scene &scene, Kind kind, std::span<const GeoPosition> pts, double radius,
                            std::stop_token stop, Subset subset = Subset::full, bool onlyDepth = false,
                            bool routing = false, RoutingDataPolicy policy = RoutingDataPolicy::allAvailable,
                            std::span<const double> segmentRadii = {}) {
    if (!(radius >= 0 && radius <= 100000) || pts.empty() || pts.size() > 100000)
        return invalid();
    return guard<Observations>([&]() -> Result<Observations> {
        if (stop.stop_requested())
            return cancelled();
        native::NavigationQuery request;
        request.kind = kind;
        request.radiusMetres = radius;
        request.segmentRadii.assign(segmentRadii.begin(), segmentRadii.end());
        request.subset = subset;
        if (routing)
            request.metadata = native::NavigationMetadata::values;
        for (auto p : pts)
            request.points.push_back(point(p));
        native::PackScope packScope(scene.mounts);
        const auto generation = native::packGeneration();
        std::vector<Path> roots;
        std::vector<std::shared_ptr<native::FeatureStore>> stores;
        std::map<const native::FeatureStore *, Path> packedAt;
        Path local;
        bool hasLocal = true;
        if (routing) {
            auto opened = routingStores(scene, policy);
            if (!opened)
                return opened.error();
            auto &sources = opened.value();
            local = std::move(sources.local);
            roots = std::move(sources.roots);
            stores = std::move(sources.list);
            packedAt = std::move(sources.packedAt);
            hasLocal = sources.hasLocal;
        } else {
            local = database(scene.options.snapshot());
            stores.push_back(scene.queryState->open(local));
        }
        std::vector<native::FeatureStore::Revision> revisions;
        for (auto &store : stores)
            revisions.push_back(store->revision());
        Observations out;
        out.complete = true;
        if (routing) {
            auto token=std::make_shared<detail::EvidenceRevision>();
            token->registry=scene.mounts;
            token->generation=generation;
            token->packs=std::move(roots);
            if (policy!=RoutingDataPolicy::installedOnly) token->local=local;
            if (hasLocal) {
                token->connection=stores.front();
                token->revision=revisions.front();
            }
            out.revision=std::move(token);
        }
        std::size_t bytes{};
        request.limit = 1000;
        const unsigned workers = routing ? native::defaultWorkerCount() : 1;
        for (auto &db : stores) {
            std::shared_ptr<detail::Pin> origin;
            if (routing) {
                origin = std::make_shared<detail::Pin>();
                origin->evidence = db;
            }
            do {
                auto results = native::queryNavigation(*db, request, stop, workers);
                if (stop.stop_requested())
                    return cancelled();
                using Issue = native::NavigationQueryIssue;
                for (auto issue : results.issues)
                    // Routing looks at the unresolved attributes of each feature.
                    if (!(routing && (issue == Issue::coverageGap || issue == Issue::incompleteAttributes)) &&
                        (!results.next || (issue != Issue::resultLimit && issue != Issue::candidateLimit)))
                        out.complete = false;
                if (!request.cursor) {
                    if (out.coverage != Coverage::covered)
                        out.coverage = Coverage(results.coverage);
                    for (auto &c : results.coverageSources)
                        out.coverageSources.push_back(source(c));
                    for (auto &g : results.coverageGaps)
                        out.gaps.push_back(geo(g));
                }
                for (auto &match : results.matches) {
                    bytes += match.record.geometry.size() + 1024;
                    if (bytes > (64U << 20))
                        return Error{ErrorCode::resourceLimit, "Spatial query exceeds geometry budget"};
                    auto entry = featureInfo(match.record, match.dataset, id(match.feature));
                    entry.id.lease = origin;
                    addRoles(entry, match);
                    // A caution may consist solely of a TXTDSC reference
                    // (e.g. Hell Gate currents). Read the immutable sibling
                    // from the same store, including installed packs.
                    const bool caution = entry.restricted || entry.id.type == "PRCARE" ||
                                         entry.objectClass == "PrecautionaryArea" || entry.id.type == "RECTRC" ||
                                         entry.id.type == "DRGARE";
                    if (routing && caution && native::hasSupportingTextReferences(match.record) &&
                        native::datasetGenerationFingerprint(match.dataset.version.fingerprint)) {
                        const auto pack = packedAt.find(db.get());
                        const bool packed = pack != packedAt.end();
                        const auto root = packed ? pack->second : cache(scene.options.snapshot());
                        const native::DatasetGeneration source(root, match.dataset.version,
                                                               packed ? root / "features.sqlite" : local, stop, packed);
                        auto docs = native::readSupportingText(source, match.dataset.metadata, match.record, {}, stop);
                        for (auto &doc : docs.documents) {
                            bytes += doc.text.size();
                            if (bytes > (64U << 20))
                                return Error{ErrorCode::resourceLimit, "Spatial query exceeds geometry budget"};
                            if (doc.status == native::SupportingTextStatus::available && !doc.truncated)
                                entry.supportingText.push_back({doc.reference, std::move(doc.text)});
                        }
                    }
                    entry.description = match.feature.name;
                    entry.distanceMeters = match.distanceMetres;
                    // The maximum depth of a dredged area is optional.
                    const bool dredged = entry.id.type == "DRGARE" || entry.id.type == "DredgedArea";
                    entry.incomplete = std::ranges::any_of(match.chartedValues, [&](const auto &v) {
                        return v.uncertain ||
                               (v.kind == native::ChartedValueKind::depthAreaLimits && !v.upperValue && !dredged);
                    }) || std::ranges::any_of(match.links, [](const auto &link) {
                        return link.resolution != native::LinkResolution::resolved;
                    });
                    if (!onlyDepth || !entry.depths.empty())
                        out.features.push_back(std::move(entry));
                }
                request.cursor = std::move(results.next);
            } while (request.cursor);
        }
        if (routing) {
            for (std::size_t i = 0; i < stores.size(); ++i)
                if (stores[i]->revision() != revisions[i])
                    out.complete = false;
            if (!hasLocal && policy!=RoutingDataPolicy::installedOnly && std::filesystem::exists(local))
                out.complete=false;
            if (native::packGeneration() != generation)
                out.complete = false;
        }
        return out;
    });
}
Land land(const nav::Land &l) { return {geo(l.point), l.metres, l.bearingTrue, l.inside, source(l.source)}; }
} // namespace
Result<routing::Outlines> routing::Outlines::open(Queries &q, RoutingDataPolicy policy) {
    auto stores = planningStores(q, policy);
    if (!stores)
        return stores.error();
    Outlines result;
    result.stores = std::move(stores.value());
    return result;
}
Result<void> routing::Outlines::visit(const GeoBounds &b, const std::function<void(const Feature &)> &visitor,
                                      std::stop_token stop) {
    std::mutex mutex;
    std::vector<decltype(seen)::iterator> added;
    const auto wanted = [&](const native::FeatureStore &store, std::int64_t row) {
        const std::lock_guard lock(mutex);
        const auto [at, fresh] = seen.emplace(&store, row);
        if (fresh)
            added.push_back(at);
        return fresh;
    };
    auto result = guard<void>([&]() -> Result<void> {
        for (const auto &store : stores)
            if (!native::visitOutlines(*store, {b.west, b.south, b.east, b.north}, [&](const native::NavigationMatch &match) {
                    auto entry = featureInfo(match.record, match.dataset, id(match.feature));
                    addRoles(entry, match);
                    visitor(entry);
                }, stop, native::defaultWorkerCount(), wanted))
                return stop.stop_requested() ? cancelled() : unavailable();
        return {};
    });
    if (!result)
        for (const auto &at : added)
            seen.erase(at);
    return result;
}
Result<Observations> Queries::depthAt(GeoPosition p, double r, std::stop_token t) const {
    return survey(scene, r ? Kind::nearest : Kind::point, {&p, 1}, r, t, Subset::full, true);
}
Result<Observations> Queries::coverageAt(GeoPosition p, std::stop_token t) const {
    return survey(scene, Kind::point, {&p, 1}, 0, t, Subset::coverage);
}
Result<Land> Queries::nearestLand(GeoPosition p, std::stop_token t) const {
    return guard<Land>([&]() -> Result<Land> {
        if (t.stop_requested())
            return cancelled();
        auto result = nav::nearestLand(*scene.queryState->open(scene.options.snapshot()), point(p), t);
        if (t.stop_requested())
            return cancelled();
        if (!result.land)
            return unavailable();
        return land(*result.land);
    });
}
Result<Observations> Queries::featuresWithin(GeoBounds b, std::stop_token t) const {
    if (!(b.north > b.south) || b.east == b.west)
        return invalid();
    GeoPosition pts[]{{b.south, b.west}, {b.south, b.east}, {b.north, b.east}, {b.north, b.west}};
    return survey(scene, Kind::polygon, pts, 0, t);
}
Result<Observations> Queries::routingEvidence(GeoBounds b, std::stop_token t) const {
    if (!(b.north > b.south) || b.east == b.west) return invalid();
    GeoPosition pts[]{{b.south,b.west},{b.south,b.east},{b.north,b.east},{b.north,b.west}};
    return survey(scene,Kind::polygon,pts,0,t,Subset::full,false,true);
}
Result<Observations> Queries::routingEvidence(std::span<const GeoPosition> p, double r, std::stop_token t, RoutingDataPolicy policy,
                                               std::span<const double> radii) const {
    return survey(scene, Kind::corridor, p, r, t, Subset::full, false, true, policy, radii);
}
Result<Observations> Queries::featuresAlongRoute(std::span<const GeoPosition> p, double r, std::stop_token t) const {
    return survey(scene, r ? Kind::corridor : Kind::polyline, p, r, t);
}
Result<Observations> Queries::depthEvidenceAlongRoute(std::span<const GeoPosition> p, double r,
                                                      std::stop_token t) const {
    return survey(scene, r ? Kind::corridor : Kind::polyline, p, r, t, Subset::full, true);
}
Result<Observations> Queries::chartCoverageAlongRoute(std::span<const GeoPosition> p, double r, std::stop_token t) const {
    return survey(scene, r ? Kind::corridor : Kind::polyline, p, r, t, Subset::coverage);
}
Result<Observations> Queries::chartCoverageAlongRoute(std::span<const GeoPosition> p, std::stop_token t) const {
    return survey(scene, Kind::polyline, p, 0, t, Subset::coverage);
}
Result<Station> Queries::nearestTideStation(GeoPosition p) const {
    native::PackScope packScope(scene.mounts);
    return nearest(scene.options.snapshot(), p, Product::tide);
}
Result<Station> Queries::nearestCurrentStation(GeoPosition p) const {
    native::PackScope packScope(scene.mounts);
    return nearest(scene.options.snapshot(), p, Product::current);
}
Result<void> Routing::resolveTide(const Queries& queries, RoutingRequest& r, std::stop_token stop) {
    if (!r.conditions || !r.conditions->station)
        return {};
    auto& c = *r.conditions;
    auto& site = *c.station;
    if (!r.accountForTides || c.minimumWaterLevelMeters || c.maximumLevelAtCrossingsMeters ||
        !(site.radiusMeters > 0 && site.radiusMeters <= 50000) ||
        !(std::abs(site.position.latitude) <= 90 && std::abs(site.position.longitude) <= 180) ||
        !(site.uncertaintyMeters > 0 && std::isfinite(site.uncertaintyMeters)) ||
        !std::isfinite(site.soundingOffsetMeters) || c.soundingDatum.empty() ||
        (site.clearanceOffsetMeters && (!std::isfinite(*site.clearanceOffsetMeters) || c.clearanceDatum.empty())) ||
        c.until <= c.from || site.id.empty() || (site.provider != "NOAA" && site.provider != "XTide"))
        return invalid();
    native::PackScope scope(queries.scene.mounts);
    auto options = queries.scene.options.snapshot();
    auto selection = request(options, site.position, Product::tide);
    selection.offline = true;
    selection.provider = site.provider == "XTide" ? hydro::Provider::xtide : hydro::Provider::noaa;
    auto report = hydro::prepare(cache(options), selection, stop);
    if (stop.stop_requested())
        return cancelled();
    for (const auto& series : report.stations) {
        if (series.station.id != site.id || series.station.provider != selection.provider ||
            series.station.distance > 1 || series.station.subordinate ||
            (series.kind != hydro::Kind::harmonic && series.kind != hydro::Kind::prediction))
            continue;
        // Include both bracketing samples. A gap must never be crossed by interpolation.
        const auto& samples = series.samples;
        if (samples.empty() || samples.front().utc > c.from || samples.back().utc < c.until)
            continue;
        auto first = std::ranges::upper_bound(samples, c.from, {}, &hydro::Sample::utc);
        if (first == samples.begin())
            continue;
        --first;
        double low = first->value, high = low;
        for (auto i = first; i != samples.end(); ++i) {
            if (!std::isfinite(i->value) || (i != first && (i->utc <= (i-1)->utc ||
                i->utc - (i-1)->utc > std::chrono::minutes(10))))
                return unavailable("Incomplete tide station series");
            low = std::min(low, double(i->value));
            high = std::max(high, double(i->value));
            if (i->utc >= c.until) {
                c.minimumWaterLevelMeters = low + site.soundingOffsetMeters - site.uncertaintyMeters;
                if (site.clearanceOffsetMeters)
                    c.maximumLevelAtCrossingsMeters = high + *site.clearanceOffsetMeters + site.uncertaintyMeters;
                return {};
            }
        }
    }
    return unavailable("No matching offline MLLW station with continuous predictions for this interval");
}

Result<Prediction> Queries::tideAt(GeoPosition p, UtcTime when, std::stop_token t) const {
    native::PackScope packScope(scene.mounts);
    return forecast(scene.options.snapshot(), p, when, Product::tide, t);
}
Result<Prediction> Queries::currentAt(GeoPosition p, UtcTime when, std::stop_token t) const {
    native::PackScope packScope(scene.mounts);
    return forecast(scene.options.snapshot(), p, when, Product::current, t);
}
Result<Sample> Queries::nextHighWater(GeoPosition p, UtcTime when, std::stop_token t) const {
    auto r = tideAt(p, when, t);
    if (!r)
        return r.error();
    if (!r.value().nextHigh)
        return unavailable();
    return *r.value().nextHigh;
}
Result<Sample> Queries::nextLowWater(GeoPosition p, UtcTime when, std::stop_token t) const {
    auto r = tideAt(p, when, t);
    if (!r)
        return r.error();
    if (!r.value().nextLow)
        return unavailable();
    return *r.value().nextLow;
}
void Queries::enableContexts(bool enabled) {
    native::PackScope packScope(scene.mounts);
    auto& q = *scene.queryState;
    std::shared_ptr<nav::Contexts> old;
    std::unique_ptr<hydro::Worker> hydroWorker;
    if (enabled && !scene.closed) {
        auto options = scene.options.snapshot();
        auto wake = [&s = scene] { s.wake(); };
        old = std::make_shared<nav::Contexts>(database(options), wake);
        hydroWorker =
            std::make_unique<hydro::Worker>(cache(options), options.network.chartsOffline(), options.hydro.days,
                                            hydro::Provider(options.hydro.provider), wake);
    }
    {
        std::lock_guard lock(q.mutex);
        q.contexts.swap(old);
        q.water.swap(hydroWorker);
        q.sampled = {};
    }
    if (!scene.closed)
        scene.invalidate();
}
void Queries::sample() {
    auto& q = *scene.queryState;
    auto contexts = q.contexts;
    if (!contexts) {
        if (q.markers)
            q.draw(scene, {});
        return;
    }
    auto center = point(scene.rendering.screenToGeo(scene.middle()));
    auto fix = scene.nav.feed.get();
    std::optional<GeoPoint> cursor, boat;
    {
        std::lock_guard lock(scene.nav.mutex);
        if (auto p = scene.nav.cursor)
            cursor = point(*p);
    }
    if (fix.state.position)
        boat = GeoPoint{fix.state.position->longitude, fix.state.position->latitude};
    contexts->submit(nav::Context::center, center);
    contexts->submit(nav::Context::cursor, cursor);
    contexts->boat(fix);
    if (q.water) {
        q.water->request(center, scene.requested[unsigned(Layer::tides)], scene.requested[unsigned(Layer::currents)],
                         !scene.loading, boat);
        auto water = q.water->read();
        contexts->stations(water);
        q.draw(scene, std::move(water));
    }
    for (unsigned i = 0; i < 3; i++) {
        auto r = contexts->read(nav::Context(i));
        if (std::exchange(q.sampled[i], r.sampled) != r.sampled)
            scene.bus->publish(ContextUpdated{Context(i)});
    }
}
ContextInfo Queries::read(Context which) const {
    ContextInfo info;
    auto& q = *scene.queryState;
    std::shared_ptr<nav::Contexts> contexts;
    {
        std::lock_guard lock(q.mutex);
        contexts = q.contexts;
    }
    if (!contexts || unsigned(which) > 2) {
        info.unavailable = true;
        return info;
    }
    auto r = contexts->read(nav::Context(which));
    if (r.position)
        info.position = geo(*r.position);
    if (r.lastKnown)
        info.lastKnown = geo(*r.lastKnown);
    if (r.fromBoat) {
        info.distanceMeters = r.fromBoat->distanceMetres;
        info.bearingTrue = r.fromBoat->initialBearingDegrees;
    }
    info.unavailable = r.unavailable;
    info.sampled = r.sampled;
    info.stale = r.fix == nav::Fix::stale;
    info.incomplete = !r.details || r.details->incomplete || !r.shore || r.shore->incomplete;
    if (r.shore && r.shore->land)
        info.nearestLand = land(*r.shore->land);
    if (r.details) {
        info.coverage = Coverage(r.details->coverage);
        for (auto& c : r.details->charts) {
            auto& d = info.depths.emplace_back();
            d.chart = source(c.chart);
            if (!info.scale && d.chart.scale)
                info.scale = d.chart.scale;
            for (auto& s : c.soundings)
                d.depths.push_back(
                    {DepthKind::sounding, s.depth, {}, geo(s.position), s.datum, s.units, "Z", s.uncertain, {}, {}, {}});
            for (auto& v : c.areas)
                d.depths.push_back(depth(v));
            for (auto& v : c.hazards)
                d.depths.push_back(depth(v));
        }
    }
    if (r.water) {
        if (auto& ref = r.water->applicable; ref && ref->series)
            info.water = prediction(*ref->series, r.water->evaluated, false);
        info.currentMetersPerSecond = r.water->current.speed;
        info.currentTrue = r.water->current.towardsTrue;
    }
    return info;
}
ContextInfo Navigation::context(Context which) const {
    return scene.queries.read(which);
}
} // namespace chart_api::chart
