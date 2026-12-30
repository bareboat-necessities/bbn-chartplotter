/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/cache_lock.hpp"
#include "cache/cache_paths.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/feature_store.hpp"
#include "charts/feature_payload.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/charts.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "charts/pack_inventory.hpp"
#include "enc/basic_enc/symbols.hpp"
#include "enc/feature_model.hpp"
#include "enc/feature_model_codec.hpp"
#include "enc/packed_geometry.hpp"
#include "enc/s57_vocabulary.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <ogr_geometry.h>
#include "sqlite/sqlite.hpp"

#include <algorithm>
#include <set>
#include <array>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <future>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace {

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

static_assert(chart::nativeFeatureShards == 4);

void testVocabularyOwnership() {
    using namespace chart;
    static_assert(sizeof(FeatureAttribute) == 48);
    const auto read = [] {
        FeatureVocabulary vocabulary;
        ChartFeature feature;
        feature.type = "CardinalBuoy";
        feature.sourceType = "BOYCAR";
        feature.sourceAttributes = {
            {"NATIONAL_INLAND_EXTENSION", std::vector<std::string>{"", "Lahn", "ä"}},
            {"NATIONAL_INLAND_EXTENSION", std::monostate{}}, {"EMPTY", std::string{}},
            {"LONG", std::string(150, 'x')}, {"rawHeights", std::vector<double>(8, -0.0)}};
        feature.attributes.push_back(feature.sourceAttributes[0].alias("list"));
        feature.attributes.push_back(feature.sourceAttributes[3].alias("text"));
        feature.attributes.emplace_back("heights", std::vector<double>(8, 0.0));
        return feature;
    };
    auto worker = std::async(std::launch::async, read);
    const auto a = read();
    auto b = worker.get();
    require(a.type.c_str() == b.type.c_str() && a.sourceType.c_str() == b.sourceType.c_str(),
            "Fixed feature vocabulary was copied per reader");
    require(a.sourceAttributes[0].code.c_str() == a.sourceAttributes[1].code.c_str() &&
            a.sourceAttributes[0].code.c_str() != b.sourceAttributes[0].code.c_str(),
            "Unknown field names escaped their dataset scope");
    const auto bytes = feature_model_codec::encode(b);
    b = {};
    feature_model_codec::decode(b, bytes);
    require(feature_model_codec::encode(b) == bytes && b.sourceAttributes[0].code == "NATIONAL_INLAND_EXTENSION" &&
            std::holds_alternative<std::monostate>(b.sourceAttributes[1].value()) &&
            std::get<std::string>(b.sourceAttributes[2].value()).empty() &&
            std::signbit(std::get<std::vector<double>>(b.sourceAttributes[4].value()).front()) &&
            !std::signbit(std::get<std::vector<double>>(b.attributes[2].value()).front()),
            "Attribute codec changed empty, missing, unknown or transformed values");
    for (const auto* record : {&a, static_cast<const ChartFeature*>(&b)}) {
        require(&record->attributes[0].value() == &record->sourceAttributes[0].value() &&
                &record->attributes[1].value() == &record->sourceAttributes[3].value(),
                "Identical long string or list buffers were duplicated");
    }
    auto saved = b.attributes[0];
    b = {};
    require(std::get<std::vector<std::string>>(saved.value()).at(2) == "ä", "A retained field lost its owner");
    for (auto text : Conversion::descriptions) {
        Conversion status;
        status = text;
        require(std::string_view(status) == text, "Conversion explanation changed");
    }
}

void testNewDatabaseDirectory(const std::filesystem::path& path) {
    bool missing = false;
    try {
        const chart::FeatureStore reader(path, chart::FeatureStore::Mode::readOnly);
    } catch (const std::runtime_error& error) {
        missing = std::string_view(error.what()).find(path.string()) != std::string_view::npos;
    }
    require(missing && !std::filesystem::exists(path.parent_path()),
            "opening a missing read-only feature database should report its path without creating directories");

    const chart::FeatureStore writer(path);
    require(std::filesystem::is_regular_file(path), "opening a new writable feature database should create its parent");
    const chart::FeatureStore reader(path, chart::FeatureStore::Mode::readOnly);
    require(reader.search({}).empty(), "a newly created feature database should be readable");
}

chart::ChartFeature feature(std::string id, std::string name, const OGRGeometry* geometry) {
    chart::ChartFeature result;
    result.sourceId = std::move(id);
    result.sourceType = "ACHARE";
    result.type = "AnchorageArea";
    result.attributes.push_back({"featureName", std::move(name)});
    result.sourceAttributes.push_back({"SCAMIN", std::int64_t{90'000}});
    result.scaleMinimum = 90'000;
    if (geometry) {
        OGREnvelope bounds;
        geometry->getEnvelope(&bounds);
        result.geometry.resize(geometry->WkbSize());
        require(geometry->exportToWkb(wkbNDR, result.geometry.data(), wkbVariantIso) == OGRERR_NONE,
                "failed to create test geometry");
        result.bounds = chart::FeatureBounds{bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    }
    return result;
}

bool sameAttributes(const std::vector<chart::FeatureAttribute>& left,
                    const std::vector<chart::FeatureAttribute>& right) {
    return std::ranges::equal(left, right, [](const auto& a, const auto& b) {
        return a.code == b.code && a.value() == b.value();
    });
}

void requireSameDataset(const chart::ChartDataset& source, const chart::ChartDataset& restored) {
    const auto metadata = [](const chart::DatasetMetadata& m) {
        return std::tie(m.standard, m.cell, m.edition, m.update, m.producer, m.horizontalCrs, m.depthUnits,
                        m.elevationUnits, m.depthDatum, m.elevationDatum, m.compilationScale, m.usageBand);
    };
    require(metadata(source.metadata) == metadata(restored.metadata), "reloaded dataset metadata changed");
    require(sameAttributes(source.metadata.sourceAttributes, restored.metadata.sourceAttributes),
            "reloaded dataset source attributes changed");
    require(source.features.size() == restored.features.size(), "reloaded dataset omitted records");
    for (std::size_t i = 0; i < source.features.size(); ++i) {
        const auto& a = source.features[i];
        const auto& b = restored.features[i];
        const auto fields = [](const chart::ChartFeature& f) {
            return std::tie(f.kind, f.sourceId, f.sourceType, f.type, f.conversion, f.geometry,
                            f.scaleMinimum, f.scaleMaximum);
        };
        require(fields(a) == fields(b), "reloaded record identity, provenance, geometry or scale changed");
        require(sameAttributes(a.attributes, b.attributes) && sameAttributes(a.sourceAttributes, b.sourceAttributes),
                "reloaded record attributes changed type, value, or order");
        require(a.bounds.has_value() == b.bounds.has_value(), "reloaded record bounds presence changed");
        if (a.bounds) {
            const auto bounds = [](const chart::FeatureBounds& box) {
                return std::tie(box.minX, box.minY, box.maxX, box.maxY);
            };
            require(bounds(*a.bounds) == bounds(*b.bounds), "reloaded record bounds changed");
        }
        require(std::ranges::equal(a.links, b.links, [](const auto& x, const auto& y) {
            const auto link = [](const chart::FeatureLink& l) {
                return std::tie(l.kind, l.targetLayer, l.targetId, l.association, l.role);
            };
            return link(x) == link(y);
        }), "reloaded associations changed or lost their target, role, or order");
    }
}

chart::ChartDataset completeDataset() {
    using namespace chart;
    const std::vector<FeatureAttribute> typed{
        {"absent", std::monostate{}}, {"large", std::numeric_limits<std::int64_t>::max()},
        {"wholeReal", 1.0}, {"precise", 0x1.0000000000001p-22}, {"logical", true},
        {"duplicate", std::string("Québec\0Harbor", 14)}, {"duplicate", std::string{}},
        {"empty", std::vector<std::int64_t>{}}, {"empty", std::vector<double>{}},
        {"empty", std::vector<std::string>{}},
        {"numbers", std::vector<std::int64_t>{std::numeric_limits<std::int64_t>::min(), 17}},
        {"values", std::vector<double>{1.0, 3.141592653589793}},
        {"text", std::vector<std::string>{"Lower low water", "Port de Québec", ""}}
    };
    ChartDataset cell;
    cell.metadata = {EncStandard::s101, "TEST", "4", "7", "CA00", "EPSG:4326", "m", "ft",
                     "27", "28", 25'000, 5, typed};
    const OGRPoint threeDimensional(-179.99, 42.5, 12.625);
    auto sounding = feature("1", "Indexed Anchorage", &threeDimensional);
    sounding.conversion = "Source sounding mapped to the S-101 feature class";
    sounding.attributes.insert(sounding.attributes.end(), typed.begin(), typed.end());
    sounding.sourceAttributes = typed;
    sounding.scaleMaximum = 6000;
    sounding.links = {
        {RecordKind::information, "informationType", "1", "AdditionalInformation", "providesInformation"},
        {RecordKind::spatial, "Point3D", "Point3D:2", "SpatialAssociation", "forward"},
        {RecordKind::feature, "Light", "missing", "Equipment", "supports"}
    };
    cell.features.push_back(std::move(sounding));
    ChartFeature information;
    information.kind = RecordKind::information;
    information.sourceId = "1";
    information.sourceType = "informationType";
    information.type = "ContactDetails";
    information.attributes = {{"featureName", std::string("Unindexed Anchorage")}};
    information.links.push_back({RecordKind::feature, "Sounding", "1", {}, "describes"});
    cell.features.push_back(std::move(information));
    auto spatial = feature("Point3D:2", "", &threeDimensional);
    spatial.kind = RecordKind::spatial;
    spatial.sourceType = "Point3D";
    spatial.type.clear();
    spatial.bounds = FeatureBounds{-180.25, 42, -179.5, 43};
    spatial.links.push_back({RecordKind::information, "informationType", "1", {}, {}});
    cell.features.push_back(std::move(spatial));
    return cell;
}

void requireQueryableLink(const std::filesystem::path& path) {
    sqlite3* handle{};
    const auto opened = sqlite3_open_v2(path.c_str(), &handle, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
    require(opened == SQLITE_OK, "failed to open the stored association fixture");
    sqlite3_stmt* raw{};
    const auto prepared = sqlite3_prepare_v2(db.get(), R"sql(
        SELECT target.type
        FROM dataset_link link
          JOIN dataset_record origin ON origin.dataset_id = link.dataset_id AND origin.ordinal = link.record_ordinal
          JOIN dataset_record target ON target.dataset_id = link.dataset_id AND target.record_kind = link.target_kind
            AND target.source_id = link.target_id AND target.source_type = link.target_layer
        WHERE origin.record_kind = 0 AND origin.source_id = '1' AND link.role = ?1
    )sql", -1, &raw, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(raw, sqlite3_finalize);
    require(prepared == SQLITE_OK && sqlite3_bind_int(raw, 1, chart::storage::symbol("providesInformation")) == SQLITE_OK &&
            sqlite3_step(query.get()) == SQLITE_ROW,
            "could not join an association to its information record");
    const auto* type = sqlite3_column_text(query.get(), 0);
    require(type && std::string_view(reinterpret_cast<const char*>(type)) == "ContactDetails" &&
                sqlite3_step(query.get()) == SQLITE_DONE,
            "association lookup resolved the wrong record kind");
}

void testRoundTrip(const std::filesystem::path& path) {
    using namespace chart;
    const auto original = completeDataset();
    {
        FeatureStore store(path);
        store.replace("charts", "retired.000", "old-edition", original);
        store.replace("charts", "test.000", "edition-4-update-7", original);
        store.removeOlderMembers("charts", "edition-4-update-7");
    }
    const FeatureStore reopened(path, FeatureStore::Mode::readOnly);
    const auto dataset = reopened.dataset("charts", "test.000");
    require(dataset.has_value(), "complete dataset could not be reconstructed after reopening");
    requireSameDataset(original, *dataset);
    require(!reopened.dataset("charts", "missing.000"), "missing member returned a dataset");
    require(!reopened.dataset("charts", "retired.000"), "retired member retained an authoritative dataset");
    require(reopened.search({"Anchorage", {}, {}}).size() == 1, "search mixed information with chart features");
    const auto described = reopened.search({"Unindexed", {}, {}});
    require(described.size() == 1 && described.front().sourceId == "1" && described.front().name == "Indexed Anchorage",
            "search by the text of an information record missed the feature that refers to it");
    const auto indexed = reopened.feature("charts", "test.000", "1");
    require(indexed && indexed->summary.name == "Indexed Anchorage",
            "information record with the same source ID replaced the indexed feature");
    requireQueryableLink(path);
}

void testSemanticReads(const std::filesystem::path& path) {
    using namespace chart;
    auto original = completeDataset();
    const OGRPoint far(-176, 43);
    original.features.push_back(feature("far", "Remote feature", &far));
    original.features.front().links.push_back({RecordKind::feature, "ACHARE", "far", "Equipment", "supports"});
    original.features.front().links.push_back({RecordKind::information, {}, "1", {}, "appearsIn"});
    original.features[1].links.front().targetLayer = "ACHARE"; // Feedback edge tests traversal cycles.
    auto otherInformation = original.features[1];
    otherInformation.sourceType = "otherInformation";
    original.features.push_back(std::move(otherInformation));
    const DatasetVersionRef version{"semantic", "first.000", "edition-4-update-7"};
    const ChartRecordKey key{RecordKind::feature, "1", "ACHARE"};
    FeatureStore writer(path);
    writer.replace(version.source, version.member, version.fingerprint, original);
    const FeatureStore reader(path, FeatureStore::Mode::readOnly, {.pageCacheKiB = 64});
    const auto meta = reader.metadata(version.source, version.member);
    require(meta && meta->version == version && meta->recordCount == original.features.size() &&
            sameAttributes(meta->metadata.sourceAttributes, original.metadata.sourceAttributes),
            "metadata query lost source identity or typed metadata");
    const auto complete = reader.dataset(version);
    require(complete.has_value(), "a valid pinned generation was unavailable through dataset()");
    requireSameDataset(original, *complete);
    const auto search = reader.search({"Indexed Anchorage", {}, {}});
    require(search.size() == 1 && search.front().datasetVersion() == version,
            "feature search result did not include its source version");
    const auto object = reader.record(version, key);
    require(object.has_value(), "typed feature read did not find its exact record kind");
    requireSameDataset({original.metadata, {original.features.front()}}, {meta->metadata, {*object}});
    const auto information = reader.record(version, {RecordKind::information, "1", "informationType"});
    require(information && information->type == "ContactDetails" &&
            !reader.record(version, {RecordKind::information, "1", {}}),
            "source identifiers were not scoped by record kind and layer");
    const auto links = reader.resolveLinks(version, key);
    require(links && links->size() == 5 && (*links)[0].link.role == "providesInformation" &&
            (*links)[0].target == ChartRecordKey{RecordKind::information, "1", "informationType"} &&
            (*links)[1].link.role == "forward" &&
            (*links)[1].target == ChartRecordKey{RecordKind::spatial, "Point3D:2", "Point3D"} &&
            (*links)[2].resolution == LinkResolution::missing && !(*links)[2].target &&
            (*links)[3].target == ChartRecordKey{RecordKind::feature, "far", "ACHARE"} &&
            (*links)[4].resolution == LinkResolution::ambiguous && !(*links)[4].target,
            "link resolution changed record namespaces, direction, roles, or recorded order");

    const auto subset = reader.subset(version, {-180, 42.49, -179.95, 42.51}, 1);
    auto selected = original;
    selected.features.pop_back(); // The ambiguous association does not resolve the second information record.
    require(subset.has_value(), "spatial subset did not find a valid version");
    requireSameDataset(selected, *subset);
    const auto empty = reader.subset(version, {-180, 42.49, -179.95, 42.51}, 0);
    require(empty && empty->features.empty(), "zero spatial result limit included records");

    {
        constexpr std::size_t limit = 1024 * 1024;
        ResourceManager resources(ResourceBudgets{.cpuBytes = limit, .temporaryBytes = 0});
        auto workspace = resources.tryReserve(ResourceKind::featureIndex, 1);
        auto held = resources.tryReserve(ResourceKind::featureIndex, limit - 1024);
        require(workspace && held, "could not constrain linked metadata workspace");
        bool denied = false;
        try { (void)reader.metadataRecord(version, key, *workspace); }
        catch (const ResourcePressure&) { denied = true; }
        require(denied && workspace->bytes() == 1, "linked metadata ignored reservation denial");
        held.reset();
        require(reader.metadataRecord(version, key, *workspace).has_value() && workspace->bytes() > 1,
                "valid linked metadata did not recover after releasing memory");

        std::vector<ChartRecordKey> mixed{key, {RecordKind::information, "1", {}},
            {RecordKind::information, "1", "informationType"}, {RecordKind::feature, "absent", {}}, key};
        auto batch = reader.metadataRecords(version, mixed, *workspace);
        require(batch.size() == mixed.size() && batch[0] && !batch[1] && batch[2] &&
                batch[2]->type == "ContactDetails" && !batch[3] && batch[4] &&
                batch[0]->links.empty() && batch[0]->sourceId == batch[4]->sourceId,
                "batched metadata lost order, ambiguity, repetitions or type filters");
        sqlite3* raw{};
        require(sqlite3_open(path.c_str(), &raw) == SQLITE_OK, "open workspace fixture");
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        require(sqlite3_exec(raw, "UPDATE dataset_record SET header_bytes=524288 WHERE ordinal=0",
                             nullptr, nullptr, nullptr) == SQLITE_OK, "set oversized metadata header");
        ResourceReservation unlimited;
        bool capped = false;
        try { (void)reader.metadataRecord(version, key, unlimited); }
        catch (const ResourcePressure&) { capped = true; }
        require(capped, "linked metadata exceeded the 1 MiB cap");
        for (const auto* value : {"9223372036854775807", "-1"}) {
            const auto sql = std::string("UPDATE dataset_record SET header_bytes=") + value + " WHERE ordinal=0";
            require(sqlite3_exec(raw, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "set malformed size");
            bool rejected = false;
            try { (void)reader.metadataRecord(version, key, unlimited); }
            catch (const ResourcePressure&) { throw; }
            catch (const std::runtime_error&) { rejected = true; }
            require(rejected, "corrupt header length bypassed the linked record budget");
        }
    }
    writer.replace(version.source, version.member, "edition-5", original);
    const auto replaced = reader.metadata(version.source, version.member);
    require(replaced && replaced->version.fingerprint == "edition-5" && !reader.dataset(version) &&
            !reader.record(version, key) && !reader.resolveLinks(version, key) &&
            !reader.subset(version, {-180, 42.49, -179.95, 42.51}),
            "old version key resolved records from a replacement dataset");
}

void testCompactCodec() {
    using namespace chart;
    using namespace chart::feature_model_codec;
    const auto check = [](std::string_view text) {
        const auto id = storage::symbol(text);
        require(storage::spelling(id) == text && storage::sharedName(id) == text,
                "compiled crosswalk missing from storage vocabulary");
    };
    check("");
    check("osea:LandArea");
    for (storage::Symbol id : {0, 1023, 1024}) {
        bool rejected = false;
        try { (void)storage::sharedName(id); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "unassigned or non-vocabulary name ID accepted");
    }
    for (auto [a, b] : s57::feature_codes) { check(a); check(b); }
    for (auto [a, b] : s57::geometry_codes) { check(a); check(b); }
    for (auto item : s57::attributes) { check(item.source); check(item.target); }
    for (auto description : Conversion::descriptions) check(description);
    require(storage::symbol("osea:provenance") == 59 && storage::symbol("osea:timestamp") == 60,
            "OSEA timestamps must have a distinct persistent ID");
    require(storage::symbol("RCID") == 1 && storage::symbol("Point3D") == 117,
            "stable storage IDs changed");
    ModelWriter names;
    names.name("osea:LandArea");
    const auto readName = [&] {
        FeatureVocabulary vocabulary;
        return ModelReader(names.data()).name();
    };
    const auto first = readName(), second = readName();
    require(&first.text() == &second.text(), "fixed names were allocated again in a second replay scope");

    ChartFeature model;
    constexpr auto nanBits = UINT64_C(0x7ff8000000002345);
    model.sourceAttributes = {{"value", -0.0}, {"array", std::vector<double>(64, -0.0)},
        {"nan", std::bit_cast<double>(nanBits)}, {"mask", std::vector<std::int64_t>(1000, 255)}};
    model.attributes = {{"value", 0.0}, {"array", std::vector<double>(64, 0.0)},
        {"copy", std::bit_cast<double>(nanBits)}, {"missing", std::monostate{}}, {"flag", false}};
    const auto encoded = encode(model);
    require(encoded.size() < 160, "repeated numeric arrays not compacted");
    ChartFeature restored;
    decode(restored, encoded);
    require(encode(restored) == encoded && !std::signbit(std::get<double>(restored.attributes[0].value())) &&
        std::signbit(std::get<double>(restored.sourceAttributes[0].value())) &&
        std::bit_cast<std::uint64_t>(std::get<double>(restored.attributes[2].value())) == nanBits,
        "binary64 bits changed during aliasing");
    const auto reject = [&](feature_model_codec::View payload) {
        try { decode(restored, payload); }
        catch (const std::runtime_error&) { return; }
        throw std::runtime_error("malformed model was accepted");
    };
    for (std::size_t i = 0; i < encoded.size(); ++i) reject(feature_model_codec::View(encoded).first(i));
    auto empty = encode(ChartFeature{});
    decode(restored, empty);
    empty.insert(empty.begin() + 1, 0x80); // Overlong zero for the first list, otherwise complete.
    reject(empty);
    for (const auto& bad : std::vector<Bytes>{
            {2}, {1, 0, 1, 1, 9, 0}, {1, 1, 1, 255},
            {1, 1, 1, 10, 255, 255, 255, 255, 127, 0}, {1, 1, 128, 8, 0},
            {1, 255, 255, 255, 255, 255, 255, 255, 255, 255, 2}}) reject(bad);
    Extensions extensions;
    ModelWriter writer(&extensions);
    for (std::size_t i = 0; i < 1500; ++i) writer.name("national:entry:" + std::to_string(i));
    writer.name(std::string(4000, 'a'));
    require(ModelReader(writer.data()).count() == storage::firstExtension, "first extension was encoded inline");
    require(extensions.data().size() <= Extensions::capacity, "unbounded extension dictionary");
    const ExtensionView dictionary(extensions.data());
    ModelReader reader(writer.data(), &dictionary);
    for (std::size_t i = 0; i < 1500; ++i) {
        require(reader.name() == "national:entry:" + std::to_string(i), "extension fallback lost a key");
    }
    require(reader.name() == std::string(4000, 'a'), "long extension lost");
    reader.finish();
    writer.clear();
    writer.name("national:entry:" + std::to_string(Extensions::entries));
    require(ModelReader(writer.data()).count() == 0, "dictionary exceeded the entry limit");
    writer.clear();
    writer.name("national:entry:0");
    require(ModelReader(writer.data()).count() == storage::firstExtension, "full dictionary forgot an existing name");

    Extensions full;
    ModelWriter keys(&full);
    for (std::size_t i = 0; i <= Extensions::capacity / 256; ++i) {
        auto key = std::to_string(i);
        key.resize(255, 'x');
        keys.clear();
        keys.name(key);
        const auto id = ModelReader(keys.data()).count();
        const ExtensionView entries(full.data());
        require(id == (i < Extensions::capacity / 256 ? storage::firstExtension + i * 256 : 0) &&
                ModelReader(keys.data(), &entries).name() == key, "dictionary byte boundary lost a key");
    }
    require(full.data().size() == Extensions::capacity, "long names did not fill the byte budget");
    // Offset one points at a byte that could be misread as a length of one.
    const Bytes embedded{2, 1, 'a', 1, 'b'};
    const ExtensionView checked(embedded);
    require(checked.name(3) == "b", "valid dictionary entry after a binary name was lost");
    ModelWriter incorrect;
    incorrect.count(storage::firstExtension + 1);
    bool interior = false;
    try { (void)ModelReader(incorrect.data(), &checked).name(); }
    catch (const std::runtime_error&) { interior = true; }
    require(interior, "a name reference pointed into a dictionary entry");
    for (const auto& malformed : std::vector<Bytes>{{0}, {3, 'a'}, {1, 'a', 1}}) {
        bool invalid = false;
        try { (void)ExtensionView(malformed); }
        catch (const std::runtime_error&) { invalid = true; }
        require(invalid, "malformed extension dictionary was accepted");
    }

    // A repeated array occupies only a few encoded bytes. Its full decoded
    // size, the ID and the geometry must all fit in the same spool record.
    const std::vector<FeatureAttribute> fields{{"RCID", std::vector<std::int64_t>(32, 1)}};
    const Bytes geometry(32, 7);
    const auto budget = 2 + sizeof(FeatureAttribute) + 32 * sizeof(std::int64_t) + geometry.size();
    ModelWriter spool;
    const auto write = [&](std::size_t limit) {
        spool.clear(limit);
        spool.string("id");
        spool.attributes(fields);
        spool.bytes(geometry);
    };
    bool oversized = false;
    try { write(budget - 1); }
    catch (const std::runtime_error&) { oversized = true; }
    require(oversized, "spool writer accepted a record over the decoded byte budget");
    write(budget);
    ModelReader replay(spool.data(), nullptr, budget);
    require(replay.string() == "id" && sameAttributes(replay.attributes(), fields) && replay.bytes() == geometry,
            "a record at the decoded limit did not replay");
    replay.finish();
}

void testBoundariesAndSearch(const std::filesystem::path& path) {
    using namespace chart;
    const auto ranks = [&] {
        sqlite3* raw{};
        require(sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK, "open rank fixture");
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        sqlite3_stmt* statement{};
        require(sqlite3_prepare_v2(raw, R"sql(
            SELECT r.source_id, rank FROM feature_text JOIN dataset_record r ON r.id=feature_text.rowid
            WHERE feature_text MATCH '"Port de"' ORDER BY rank, r.source_id
        )sql", -1, &statement, nullptr) == SQLITE_OK, "prepare rank fixture");
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(statement, sqlite3_finalize);
        std::vector<std::pair<std::string, double>> result;
        int status;
        while ((status = sqlite3_step(statement)) == SQLITE_ROW) {
            result.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)),
                                sqlite3_column_double(statement, 1));
        }
        require(status == SQLITE_DONE, "read ranks");
        return result;
    };
    FeatureStore store(path);
    ChartDataset cell;
    cell.metadata.cell = "Band6";
    cell.metadata.usageBand = 6;
    const OGRPoint p(3, 40, -1.5);
    auto parent = feature("land", "Port de Sóller ميناء 上海 東京 부산", &p);
    parent.sourceType = "osea:LandArea";
    parent.type = "LandArea";
    parent.sourceAttributes.emplace_back("national:Ω", std::string("quartzite"));
    parent.sourceAttributes.emplace_back("osea:timestamp", std::int64_t{1704067200});
    parent.scaleMaximum = -0.0;
    parent.bounds->minX = -0.0;
    auto coast = parent;
    coast.sourceId += "/boundary";
    coast.sourceType = "osea:boundary";
    coast.type = "Coastline";
    OGRLineString shore;
    shore.addPoint(3.1, 40.1);
    shore.addPoint(3.2, 40.2);
    auto boundary = feature({}, {}, &shore);
    coast.geometry = std::move(boundary.geometry);
    coast.bounds = boundary.bounds;
    auto other = parent;
    other.sourceId = "other";
    auto distinct = coast;
    distinct.sourceId = "other/boundary";
    distinct.type = "LandArea";
    distinct.sourceAttributes.emplace_back("national:Ω", std::string("different"));
    cell.features = {parent, coast, other, distinct};
    for (const auto* id : {"Edge:0", "Edge:0003", "Edge:3", "Edge:4294967296", "ConnectedNode:12345", "Edge:-1"}) {
        auto& item = cell.features.emplace_back();
        item.kind = RecordKind::spatial;
        item.sourceId = id;
        item.sourceType = "unknown layer";
        cell.features[0].links.push_back({RecordKind::spatial, {}, id, "1234", "01"});
    }
    const DatasetVersionRef version{"osea", "tile", "1"};
    store.replace(version.source, version.member, version.fingerprint, cell);
    const auto saved = store.dataset(version).value();
    requireSameDataset(cell, saved);
    {
        sqlite3* raw{};
        require(sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK, "storage fixture");
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        sqlite3_stmt* statement{};
        require(sqlite3_prepare_v2(raw, R"sql(
            SELECT count(owner), count(*) FILTER (WHERE ordinal=1 AND payload IS NULL),
                   count(*) FILTER (WHERE source_id IN (2,50,197521) AND typeof(source_id)='integer'),
                   count(*) FILTER (WHERE source_id='Edge:0003' AND typeof(source_id)='text')
            FROM dataset_record
        )sql", -1, &statement, nullptr) == SQLITE_OK, "prepare physical record checks");
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(statement, sqlite3_finalize);
        require(sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int(statement, 0) == 1 &&
                sqlite3_column_int(statement, 1) == 1 && sqlite3_column_int(statement, 2) == 3 &&
                sqlite3_column_int(statement, 3) == 1, "boundary ownership or persistent primitive IDs changed");
    }
    require(std::signbit(saved.features[0].bounds->minX) && std::signbit(saved.features[0].scaleMaximum),
            "SQL discarded signed zero");
    const auto checkCoast = [&] {
        const auto hits = store.search({"quartzite", {}, FeatureQueryExtent{3.14, 40.14, 3.16, 40.16}});
        require(hits.size() == 1 && hits.front().sourceId == coast.sourceId, "coastline lost its shared search token");
    };
    checkCoast();
    const auto storedCoast = store.feature(version.source, version.member, coast.sourceId);
    require(storedCoast && storedCoast->geometry == coast.geometry,
            "shared fields replaced the coastline's independent spatial index or geometry");
    const auto resolved = store.resolveLinks(version, 0).value();
    require(resolved.size() == 6, "missing primitive resolutions");
    for (std::size_t i = 0; i < resolved.size(); ++i) {
        const auto& expected = cell.features.front().links[i];
        require(resolved[i].resolution == LinkResolution::resolved &&
                resolved[i].target == ChartRecordKey{RecordKind::spatial, expected.targetId, "unknown layer"},
                "primitive suffix was folded or lost");
    }
    for (const auto* term : {"Port de", "ميناء", "上海", "東京", "부산", "quartzite"}) {
        require(store.search({term, {}, {}}).size() == 3, "phrase, Unicode or extension lookup changed");
    }
    require(store.search({"Port de", {}, {}, 1}).size() == 1 &&
            store.search({"Palma", {}, {}, 3}).empty() &&
            store.search({"quartzite", {}, {}, 0}).empty() &&
            store.search({"東京", {}, {}, 3}).size() == 3,
            "a repeated search retained a previous phrase or limit");
    require(store.search({"quartzite", {}, FeatureQueryExtent{4, 40, 5, 41}}).empty() &&
            store.search({"quartzite", {}, FeatureQueryExtent{3.14, 40.14, 3.16, 40.16}}).size() == 1,
            "a repeated search retained a previous extent");
    require(store.search({{}, "Coastline", {}}).size() == 1 &&
            storedCoast->sourceAttributes.find("quartzite") != std::string::npos,
            "shared coastline not available for inspection");
    const auto baseline = ranks();
    require(baseline.size() == 3, "missing FTS rows");
    ChartDataset transient;
    transient.metadata.cell = "extra";
    transient.features.push_back(feature("transient", "Port de Palma", &p));
    for (int i = 0; i != 3; ++i) {
        store.replace("osea", "extra", "insert", transient);
        require(ranks().size() == 4, "reinstalled row missing");
        store.removeOlderMembers("osea", "1");
        require(ranks() == baseline && store.search({"Palma", {}, {}}).empty(), "retirement changed BM25 or left tokens");
    }
    // A damaged retiring row must not affect the surviving documents.
    auto damaged = transient;
    damaged.features.push_back(feature("damaged", "Port de Cabrera", &p));
    const auto damage = [&](const char* sql) {
        sqlite3* raw{};
        require(sqlite3_open(path.c_str(), &raw) == SQLITE_OK, "open damaged dataset fixture");
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        require(sqlite3_exec(raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK && sqlite3_changes(raw) == 1,
                "could not change one field payload");
    };
    // A valid but changed field stream cannot reconstruct the old tokens.
    // Replace ordinal zero in place so its row ID can immediately be reused.
    auto changed = damaged;
    changed.features.front().sourceAttributes.emplace_back("NOBJNM", std::string("feldspar"));
    store.replace("osea", "extra", "changed", changed);
    damage("UPDATE dataset_record SET payload=(SELECT payload FROM dataset_record WHERE source_id='damaged') "
           "WHERE source_id='transient'");
    require(store.dataset({"osea", "extra", "changed"}).has_value() && store.search({"feldspar", {}, {}}).size() == 1,
            "changed payload must still decode and have its original search posting");
    store.replace("osea", "extra", "corrected", transient);
    require(store.search({"feldspar", {}, {}}).empty(), "a reused row ID inherited stale search tokens");
    store.removeOlderMembers("osea", "1");
    require(ranks() == baseline, "changed retiring fields affected scores for surviving charts");
    store.replace("osea", "extra", "bad", damaged);
    damage("UPDATE dataset_record SET payload=x'01' WHERE source_id='damaged'");
    store.removeOlderMembers("osea", "1");
    require(ranks() == baseline && store.search({"Cabrera", {}, {}}).empty() &&
            store.search({"Palma", {}, {}}).empty(), "FTS deletion changed rankings or left old hits");
    checkCoast();
    store.replace("osea", "extra", "bad", damaged);
    damage("UPDATE dataset_record SET payload=x'01' WHERE source_id='damaged'");
    store.replace("osea", "extra", "fixed", transient);
    require(store.search({"Cabrera", {}, {}}).empty() && ranks().size() == 4,
            "replacement did not remove damaged FTS content");
    checkCoast();
    store.removeOlderMembers("osea", "1");
    require(ranks() == baseline, "FTS ranks changed after a recovered replacement");
    store.replace("osea", "tile", "2", transient);
    require(store.search({"quartzite", {}, {}}).empty() && ranks().size() == 1, "old coastline tokens survived");
    store.replace("osea", "extra", "bad", damaged);
    const auto beforeFailure = ranks();
    damage("UPDATE dataset_record SET payload=x'01' WHERE source_id='damaged'");
    damage("UPDATE dataset_record SET payload=x'01' WHERE dataset_id IN (SELECT id FROM dataset WHERE member='tile')");
    bool failed = false;
    try { store.removeOlderMembers("osea", "2"); } catch (const std::runtime_error&) { failed = true; }
    require(failed && ranks() == beforeFailure && store.contains("osea", "extra", "bad"),
            "an unreadable surviving row committed an incomplete FTS reconstruction");
}

void testSchemaRejection(const std::filesystem::path& root) {
    using namespace chart;
    std::filesystem::create_directories(root);
    const auto rejected = [](auto open) {
        try { open(); } catch (const std::runtime_error&) { return true; }
        return false;
    };
    const auto mark = [](const auto& file, int version) {
        auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(), ("PRAGMA user_version=" + std::to_string(version)).c_str());
        sqlite::execute(db.get(), "CREATE TABLE sentinel(value); INSERT INTO sentinel VALUES(42)");
    };
    const auto preserved = [](const auto& file, int version) {
        auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READONLY);
        sqlite::Statement row(db.get(), "SELECT user_version,value FROM pragma_user_version,sentinel");
        require(row.row() && row.integer(0) == version && row.integer(1) == 42,
                "Rejected database was reset or migrated");
    };
    for (const int version : {0, 1, 7, 8, 12}) {
        const auto file = root / ("features-" + std::to_string(version));
        { FeatureStore fresh(file); }
        mark(file, version);
        for (const auto mode : {FeatureStore::Mode::readOnly, FeatureStore::Mode::readWrite,
                                FeatureStore::Mode::maintenance}) {
            require(rejected([&] { FeatureStore index(file, mode); }), "Incompatible feature schema accepted");
        }
        preserved(file, version);
    }
    for (const int version : {0, 1, 2, 3, 4, 6}) {
        const auto file = root / ("inventory-" + std::to_string(version));
        const auto index = root / ("bound-" + std::to_string(version));
        if (version) {
            InventoryStore fresh(file);
            FeatureStore writer(index, FeatureStore::Mode::readWrite, {.inventory = file});
        }
        mark(file, version);
        require(rejected([&] { InventoryStore inventory(file); }), "Incompatible inventory accepted");
        if (version) {
            require(rejected([&] { FeatureStore reader(index, FeatureStore::Mode::readOnly); }),
                    "Feature query attached an incompatible inventory");
        }
        FeatureStore standalone(root / "standalone");
        require(rejected([&] { standalone.bindInventory(file); }), "Bound an incompatible inventory");
        preserved(file, version);
    }
}

// A cache directory with one installed NOAA cell.
chart::DatasetVersionRef preparePortableCache(const std::filesystem::path& cache, unsigned shards) {
    using namespace chart;
    namespace fs = std::filesystem;
    fs::create_directories(cache / "noaa");
    const auto source = cache / "noaa" / "US5MOVE1.zip";
    std::ofstream(source).put('\n');
    InventoryRevision revision;
    revision.identity = revision.cell.cell = "US5MOVE1";
    revision.cell.provider = ChartProvider::noaa;
    revision.cell.source = source;
    revision.cell.fingerprint.assign(64, 'e');
    revision.status = InventoryStatus::prepared;
    revision.generationManifest = "dataset-generations/move.manifest";
    const DatasetVersionRef version{datasetSourceRecord(cache, portablePathText(source)), {}, revision.cell.fingerprint};
    require(version.source == "noaa/US5MOVE1.zip", "a source inside the cache kept its absolute path");
    ChartDataset cell;
    cell.metadata.cell = revision.cell.cell;
    const OGRPoint position(1, 1);
    cell.features.push_back(feature("mark", "Portable seamark", &position));
    InventoryStore inventory(cache / "chart-inventory.sqlite");
    FeatureStore writer(cache / "features.sqlite", FeatureStore::Mode::readWrite,
                        {.inventory = cache / "chart-inventory.sqlite", .shards = shards});
    writer.stage(version, cell);
    require(inventory.activateGeneration(revision, 0), "could not install the portable cell");
    return version;
}

// Whether any cache database still names the directory of `cache`.
bool namesDirectory(const std::filesystem::path& cache, const std::filesystem::path& directory) {
    const auto text = std::filesystem::weakly_canonical(directory).string();
    for (const auto& entry : std::filesystem::recursive_directory_iterator(cache)) {
        if (!entry.is_regular_file()) continue;
        std::ifstream input(entry.path(), std::ios::binary);
        const std::string bytes(std::istreambuf_iterator<char>(input), {});
        if (bytes.find(text) != std::string::npos) return true;
    }
    return false;
}

// A cache moved or copied as a whole, here or after unpacking it on another
// installation, keeps its prepared charts.
void testCacheRelocation(const std::filesystem::path& root, unsigned shards) {
    using namespace chart;
    namespace fs = std::filesystem;
    const auto original = root / "original";
    const auto version = preparePortableCache(original, shards);
    require(!namesDirectory(original, original), "a cache file names its own directory");
    const auto moved = root / "moved";
    fs::rename(original, moved);
    const auto visible = [&](const fs::path& cache) {
        const FeatureStore reader(cache / "features.sqlite", FeatureStore::Mode::readOnly);
        const auto found = reader.search({});
        return found.size() == 1 && found.front().datasetVersion() == version;
    };
    {
        const InventoryStore inventory(moved / "chart-inventory.sqlite");
        const auto head = inventory.active("installed", "US5MOVE1", false);
        require(head && head->cell.source == fs::canonical(moved) / "noaa" / "US5MOVE1.zip",
                "a moved inventory did not resolve its source in the new directory");
        require(visible(moved), "a moved cache hid its charts from a reader");
        const FeatureStore writer(moved / "features.sqlite", FeatureStore::Mode::readWrite,
                                  {.inventory = moved / "chart-inventory.sqlite", .shards = shards});
        require(writer.containsManaged(version), "a moved cache rejected or lost its feature index");
    }
    fs::copy(moved, original, fs::copy_options::recursive);
    {
        const InventoryStore inventory(original / "chart-inventory.sqlite");
        const FeatureStore writer(original / "features.sqlite", FeatureStore::Mode::readWrite,
                                  {.inventory = original / "chart-inventory.sqlite", .shards = shards});
        require(writer.containsManaged(version) && visible(original) && visible(moved),
                "a copy beside its original did not keep its charts");
        require(!namesDirectory(original, moved) && !namesDirectory(moved, original), "copies refer to each other");
    }
    // An index outside the cache still names its inventory absolutely.
    const auto external = root / "external" / "features.sqlite";
    fs::create_directories(external.parent_path());
    {
        const FeatureStore writer(external, FeatureStore::Mode::readWrite, {.inventory = moved / "chart-inventory.sqlite"});
    }
    auto db = sqlite::open(external.string().c_str(), SQLITE_OPEN_READONLY);
    sqlite::Statement bound(db.get(), "SELECT path FROM generation_inventory_path");
    require(bound.row() && fs::path(bound.text(0)) == fs::canonical(moved / "chart-inventory.sqlite"),
            "an index outside the cache lost its inventory");
}

void testMisplacedObjects(const std::filesystem::path& path) {
    using namespace chart;
    const OGRPoint west(-74, 40), east(-73, 41), beyond(-73.5, 95), around(286.5, 40.5);
    ChartDataset cell;
    cell.metadata.cell = "MISPLACED";
    cell.features = {feature("west", "West", &west), feature("latitude", "Too far north", &beyond),
                     feature("longitude", "Too far east", &around), feature("east", "East", &east)};
    FeatureStore store(path);
    store.replace("source", "", "misplaced", cell);
    const auto candidates = [&](FeatureQueryExtent view) {
        std::vector<std::string> found;
        const auto scan = store.visitSpatialCandidates(view, {}, {}, 10, [](const auto&) {}, [&](const auto& item) {
            require(item.summary.extent.has_value() == (item.summary.sourceId == "west"), "Wrong extent");
            found.push_back(item.summary.sourceId);
            return true;
        });
        require(!scan.next, "The scan stopped early");
        std::ranges::sort(found);
        return found;
    };
    require(candidates({-74.01, 39.99, -73.99, 40.01}) == std::vector<std::string>{"latitude", "longitude", "west"},
            "An object with an impossible position is missing on its chart");
    require(candidates({-72, 39.99, -71, 40.01}).empty(), "An object with an impossible position left its chart");
}

void testExactSpatialGeometry(const std::filesystem::path& path) {
    using namespace chart;
    OGRLineString crossing;
    crossing.addPoint(-179.99, 0);
    crossing.addPoint(179.99, 0);
    OGRPolygon polygon;
    for (const auto halfWidth : {2., 1.}) {
        OGRLinearRing ring;
        ring.addPoint(-halfWidth, 10 - halfWidth);
        ring.addPoint(halfWidth, 10 - halfWidth);
        ring.addPoint(halfWidth, 10 + halfWidth);
        ring.addPoint(-halfWidth, 10 + halfWidth);
        ring.closeRings();
        require(polygon.addRing(&ring) == OGRERR_NONE, "could not make a test polygon ring");
    }
    ChartDataset cell;
    cell.metadata.cell = "EXACT";
    cell.features.push_back(feature("line", "Dateline crossing", &crossing));
    cell.features.push_back(feature("area", "Area with a hole", &polygon));
    FeatureStore store(path);
    const DatasetVersionRef version{"source", "", "exact"};
    store.replace(version.source, version.member, version.fingerprint, cell);
    // Misses the ordinary box, intersects it, then wraps. Each scan
    // must report the wide feature exactly once with and without a type.
    for (const FeatureQueryExtent view : {FeatureQueryExtent{179.995, -0.01, 180, 0.01},
            {-0.005, -0.01, 0.005, 0.01}, {179.995, -0.01, -179.995, 0.01}}) {
        for (const auto* type : {"", "ACHARE", "M_COVR"}) {
            int seen{};
            const auto result = store.visitSpatialCandidates(view, type, {}, 1, [](const auto&) {
                throw std::runtime_error("Unexpected coverage");
            }, [&](const auto& item) {
                require(item.summary.sourceId == "line", "Wrong wide candidate");
                ++seen;
                return true;
            });
            require(!result.next && seen == (std::string_view(type) == "M_COVR" ? 0 : 1),
                    "Wide candidate missed or duplicated by navigation");
        }
    }
    const auto dateline = store.subset(version, {179.98, -0.01, -179.98, 0.01});
    const auto greenwich = store.subset(version, {-0.01, -0.01, 0.01, 0.01});
    const auto hole = store.subset(version, {0, 10, 0, 10});
    const auto surface = store.subset(version, {0, 11.5, 0, 11.5});
    require(dateline && dateline->features.size() == 1 && greenwich && greenwich->features.empty(),
            "exact spatial query stretched dateline-crossing geometry around the world");
    require(hole && hole->features.empty() && surface && surface->features.size() == 1,
            "exact spatial query ignored polygon holes or point extents");
}

void testSharedS57FeatureName(const std::filesystem::path& path) {
    using namespace chart;
    // NOAA US1GLBEA has two M_COVR records with this LNAM and different RCIDs.
    const std::string longName = "0226FF5C4A3B639B";
    const auto coverage = [&](double west, std::int64_t rcid) {
        OGRPolygon polygon;
        OGRLinearRing ring;
        ring.addPoint(west, 42);
        ring.addPoint(west + 1, 42);
        ring.addPoint(west + 1, 43);
        ring.addPoint(west, 43);
        ring.closeRings();
        require(polygon.addRing(&ring) == OGRERR_NONE, "could not make a test coverage polygon");
        auto result = feature(longName, "", &polygon);
        result.sourceType = "M_COVR";
        result.type = "DataCoverage";
        result.sourceAttributes = {{"LNAM", longName}, {"RCID", rcid}};
        return result;
    };
    ChartDataset cell;
    cell.metadata.cell = "US1GLBEA";
    cell.features = {coverage(-73, 2619), coverage(-71, 2620), feature("origin", "", nullptr)};
    cell.features[1].links.push_back({RecordKind::feature, "ACHARE", "origin", {}, {}});
    cell.features.back().links.push_back({RecordKind::feature, {}, longName, {}, {}});

    const DatasetVersionRef version{"coverage", "US1GLBEA.000", "edition-1"};
    {
        FeatureStore writer(path);
        writer.replace(version.source, version.member, version.fingerprint, cell);
    }
    const FeatureStore store(path, FeatureStore::Mode::readOnly);
    const auto replayed = store.dataset(version);
    require(replayed.has_value(), "dataset with a shared S-57 feature name was unavailable");
    requireSameDataset(cell, *replayed);
    for (std::size_t index = 0; index < 2; ++index) {
        const auto record = store.recordAtOrdinal(version, index);
        require(record && record->geometry == cell.features[index].geometry &&
                    sameAttributes(record->sourceAttributes, cell.features[index].sourceAttributes),
                "a feature bearing the shared name lost its exact source record ordinal");
    }
    require(store.search({{}, "M_COVR", {}}).size() == 2 &&
                !store.feature(version.source, version.member, longName) &&
                !store.record(version, {RecordKind::feature, longName, "M_COVR"}),
            "shared feature names should index both records without resolving an ambiguous lookup");
    const auto links = store.resolveLinks(version, {RecordKind::feature, "origin", "ACHARE"});
    require(links && links->size() == 1 && links->front().resolution == LinkResolution::ambiguous &&
                !links->front().target,
            "a link to the shared name chose an arbitrary target");
    const auto firstLinks = store.resolveLinks(version, std::size_t{0});
    const auto secondLinks = store.resolveLinks(version, std::size_t{1});
    require(firstLinks && firstLinks->empty() && secondLinks && secondLinks->size() == 1 &&
                secondLinks->front().target == ChartRecordKey{RecordKind::feature, "origin", "ACHARE"},
            "picking either coverage feature did not resolve its own outgoing links");

    std::size_t coverageCount = 0;
    std::size_t candidateCount = 0;
    const auto checkCandidate = [&](std::size_t& count, const IndexedFeature& candidate) {
        const auto details = candidate.details();
        const auto& expected = cell.features.at(count++);
        require(details.record.sourceId == longName && details.record.geometry == expected.geometry &&
                    sameAttributes(details.record.sourceAttributes, expected.sourceAttributes),
                "spatial lookup did not return details for the exact matching coverage feature");
    };
    const auto scan = store.visitSpatialCandidates({-73, 42, -70, 43}, "M_COVR", {}, 10,
        [&](const IndexedFeature& candidate) { checkCandidate(coverageCount, candidate); },
        [&](const IndexedFeature& candidate) {
            checkCandidate(candidateCount, candidate);
            return true;
        });
    require(!scan.next && coverageCount == 2 && candidateCount == 2,
            "spatial lookup did not visit both coverage polygons");
}

void run(const std::filesystem::path& path) {
    using namespace chart;
    const OGRPoint close(-179.99, 0);
    const OGRPoint far(179.97, 0);
    OGRLineString misleadingExtent;
    misleadingExtent.addPoint(179.9, 0);
    misleadingExtent.addPoint(179.9, 0.1);
    misleadingExtent.addPoint(179.999, 0.1);
    ChartDataset cell;
    cell.metadata.cell = "TEST";
    cell.metadata.edition = "1";
    cell.features.push_back(feature("1", "East Anchorage", &close));
    cell.features.push_back(feature("2", "West Anchorage", &far));
    cell.features.push_back(feature("3", "Outlying Anchorage", &misleadingExtent));
    cell.features.back().sourceType = "RESARE";
    cell.features.back().type = "RestrictedArea";
    cell.features.push_back(feature("4", "Missing Geometry", nullptr));

    FeatureStore store(path);
    store.replace("archive", "test.000", "before", cell);
    require(store.contains("archive", "test.000", "before"), "first generation missing");
    {
        auto db = sqlite::open(path.c_str(), SQLITE_OPEN_READONLY);
        const sqlite::Statement absent(db.get(), "SELECT geometry FROM dataset_record WHERE source_id='4'");
        require(absent.row() && absent.null(0), "Missing geometry must remain SQL NULL");
    }
    store.replace("archive", "test.000", "before", cell);
    require(store.search({"anchorage", "ACHARE", {}}).size() == 2, "text or class filter failed");
    require(store.search({"\" OR (", {}, {}}).empty(), "search interpreted SQL or FTS syntax");
    require(store.search({{}, {}, FeatureQueryExtent{179.95, -0.01, -179.95, 0.01}}).size() == 3,
            "antimeridian extent query missed an indexed feature");
    // Cycle through more query shapes than the connection can retain.
    const std::optional<FeatureQueryExtent> extents[]{
        {}, FeatureQueryExtent{-180, -1, 180, 1}, FeatureQueryExtent{179.95, -0.01, -179.95, 0.01}};
    for (const auto limit : {4u, 3u}) {
        for (const auto& extent : extents) {
            for (std::string text : {"", "anchorage"}) {
                for (std::string type : {"", "ACHARE"}) {
                    const auto hits = store.search({text, type, extent, limit});
                    const auto expected = (extent || !text.empty() ? 3u : 4u) - (type.empty() ? 0u : 1u);
                    const auto restricted = std::ranges::find(hits, "3", &FeatureSearchResult::sourceId);
                    require(hits.size() == std::min(expected, limit) && (restricted != hits.end()) == type.empty(),
                            "search results changed after statement eviction");
                }
            }
        }
    }
    const auto subset = store.subset({"archive", "test.000", "before"}, {179.95, -0.01, -179.95, 0.01});
    require(subset && subset->features.size() == 2 && subset->features[0].sourceId == "1" &&
            subset->features[1].sourceId == "2", "exact subset did not reject an overlapping but disjoint envelope");
    const auto matches = store.nearby(179.998, 0, 3, "AnchorageArea");
    require(matches.size() == 2 && matches.front().feature.sourceId == "1" && matches.back().feature.sourceId == "2",
            "nearby query missed the antimeridian or measured against the bounds");
    const auto object = store.feature("archive", "test.000", "1");
    require(object && object->scaleMinimum == 90'000 && object->geometry == cell.features.front().geometry &&
            object->sourceAttributes == "{\"SCAMIN\":90000}", "feature detail lost stored data");
    const auto withoutGeometry = store.feature("archive", "test.000", "4");
    require(withoutGeometry && !withoutGeometry->summary.extent, "record inherited another feature's coordinates");

    // An interrupted write must leave the previous generation readable.
    std::stop_source cancelled;
    cancelled.request_stop();
    bool cancellationReported = false;
    try {
        store.replace("archive", "test.000", "after", cell, cancelled.get_token());
    } catch (const std::exception&) {
        cancellationReported = true;
    }
    require(cancellationReported && store.contains("archive", "test.000", "before"), "canceled write changed data");
    {
        sqlite3* raw{};
        const auto status = sqlite3_open(path.c_str(), &raw);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        require(status == SQLITE_OK && sqlite3_exec(db.get(), R"sql(
            CREATE TRIGGER reject_test_feature BEFORE INSERT ON dataset_record
            WHEN new.source_id = 'rejected'
            BEGIN SELECT RAISE(ABORT, 'test feature insert failure'); END
        )sql", nullptr, nullptr, nullptr) == SQLITE_OK, "could not install a failing feature insert");
    }
    cell.features.push_back(feature("rejected", "", nullptr));
    bool rejectedWrite = false;
    try {
        store.replace("archive", "test.000", "after", cell);
    } catch (const std::exception&) {
        rejectedWrite = true;
    }
    require(rejectedWrite && store.contains("archive", "test.000", "before") &&
            store.search({"anchorage", {}, {}}).size() == 3, "failed transaction damaged the previous index");
    require(store.record({"archive", "test.000", "before"}, {RecordKind::feature, "1", "ACHARE"}).has_value() &&
            !store.record({"archive", "test.000", "after"}, {RecordKind::feature, "1", "ACHARE"}),
            "failed replacement changed the pinned semantic generation");
    cell.features.pop_back();
    cell.features.erase(cell.features.begin());
    store.replace("archive", "retired.000", "before", cell);
    store.replace("archive", "test.000", "after", cell);
    store.removeOlderMembers("archive", "after");
    const FeatureStore reopened(path, FeatureStore::Mode::readOnly);
    require(reopened.contains("archive", "test.000", "after") &&
            !reopened.contains("archive", "retired.000", "before") &&
            reopened.search({"East Anchorage", {}, {}}).empty(), "old feature index rows survived replacement");
}

void testNearbyProjection(const std::filesystem::path& path) {
    using namespace chart;
    // Identical 3D features take the unmodified projection path. The point
    // distance operation is 2D in both cases.
    ChartDataset dataset;
    dataset.metadata.cell = "Nearby";
    const auto add = [&](const std::string& id, OGRGeometry& geometry) {
        dataset.features.push_back(feature(id, "test", &geometry));
        geometry.set3D(true);
        auto reference = feature(id + "-reference", "test", &geometry);
        reference.type = "Reference";
        reference.sourceType = "Reference";
        dataset.features.push_back(std::move(reference));
    };
    OGRLineString coast;
    for (int i = -200; i <= 200; ++i) coast.addPoint(i * .005, .001 + .0001 * std::sin(i));
    add("coast", coast);
    const auto square = [](double x, double radius) {
        OGRLinearRing ring;
        for (int i = 0; i < 50; ++i) ring.addPoint(x - radius + i * radius / 25, -radius);
        ring.addPoint(x + radius, -radius);
        ring.addPoint(x + radius, radius);
        ring.addPoint(x - radius, radius);
        ring.closeRings();
        return ring;
    };
    OGRPolygon island;
    auto outer = square(0, 1);
    auto lake = square(0, .006);
    auto distant = square(.5, .01);
    island.addRing(&outer);
    island.addRing(&lake);
    island.addRing(&distant);
    OGRPolygon neighbour;
    auto shore = square(2, .1);
    neighbour.addRing(&shore);
    OGRMultiPolygon islands;
    islands.addGeometry(&neighbour);
    islands.addGeometry(&island);
    add("islands", islands);
    FeatureStore store(path);
    store.replace("local", "nearby", "one", dataset);
    for (const double x : {0., .005, .01, .5, .999, 1.5, 2.}) {
        for (const double radius : {.05, .5, 5.}) {
            const auto hits = store.nearby(x, 0, radius, "AnchorageArea");
            const auto full = store.nearby(x, 0, radius, "Reference");
            require(hits.size() == full.size(), "nearby projection changed membership");
            for (std::size_t i = 0; i < hits.size(); ++i) {
                require(hits[i].feature.sourceId + "-reference" == full[i].feature.sourceId &&
                        std::abs(hits[i].distanceNm - full[i].distanceNm) < 1e-10,
                        "nearby projection changed distance or order");
            }
        }
    }
}

void testGeographicShards(const std::filesystem::path& root, unsigned count) {
    using namespace chart;
    std::vector<FeatureRegion> regions;
    for (unsigned i = 0; i < count; ++i)
        regions.push_back({"cell" + std::to_string(i), 139. + i * .01, 35., 100});
    const auto file = root / "features.sqlite";
    FeatureStore writer(file, FeatureStore::Mode::readWrite, {.shards = count, .regions = regions});
    ChartDataset cell;
    std::set<std::string> expected;
    for (const auto& region : regions) {
        cell.metadata.cell = region.key;
        const OGRPoint point(region.longitude, region.latitude);
        cell.features = {feature(region.key, "Harbour", &point)};
        writer.replace("test", region.key + ".osea", "first", cell);
        expected.insert(region.key);
    }
    auto rootDb = sqlite::open(file.string().c_str(), SQLITE_OPEN_READONLY);
    const sqlite::Statement distinct(rootDb.get(), "SELECT count(DISTINCT shard) FROM feature_route");
    require(distinct.row() && distinct.integer(0) == count, "unbalanced equal-weight regions");
    const FeatureStore reader(file, FeatureStore::Mode::readOnly);
    require(reader.search({"Harbour", {}, {}, 2}).size() == 2 &&
            reader.nearby(139., 35., 20., {}, 3).size() == 3, "sharded result limit");
    const FeatureQueryExtent box{138., 34., 140., 36.};
    std::optional<SpatialQueryCursor> cursor;
    std::optional<SpatialQueryCursor> first;
    do {
        const auto result = reader.visitSpatialCandidates(box, {}, cursor, 1, [](const auto&) {},
            [&](const auto& item) {
                require(expected.erase(item.summary.cell) == 1, "repeated candidate");
                require(item.details().record.sourceId == item.summary.cell, "wrong shard details");
                return true;
            });
        require(!result.catalogueChanged && !result.cancelled, "unstable spatial cursor");
        cursor = result.next;
        if (!first) first = cursor;
    } while (cursor);
    require(expected.empty() && first.has_value(), "missing cross-shard candidates");
    std::reverse(regions.begin(), regions.end());
    for (auto& c : regions) c.longitude *= -1;
    FeatureStore update(file, FeatureStore::Mode::readWrite, {.shards = 2, .regions = regions});
    update.replace("test", "cell0.osea", "second", cell);
    require(reader.contains("test", "cell0.osea", "second") &&
            !reader.contains("test", "cell0.osea", "first") && reader.search({}).size() == count,
            "catalogue change rerouted an existing cell");
    require(reader.visitSpatialCandidates(box, {}, first, 1, [](const auto&) {},
        [](const auto&) { return true; }).catalogueChanged, "stale cross-shard cursor");
}

void testManagedPublication(const std::filesystem::path& root, unsigned shards = 1) {
    using namespace chart;
    const auto authority = root / "chart-inventory.sqlite";
    const auto index = root / "features.sqlite";
    InventoryStore inventory(authority);
    FeatureStore writer(index, FeatureStore::Mode::readWrite, {.shards = shards});
    const FeatureStore beforeBind(index, FeatureStore::Mode::readOnly);
    writer.bindInventory(authority);
    const FeatureStore reader(index, FeatureStore::Mode::readOnly);
    DatasetVersionRef first{"/test/chart.zip", "TEST.000", std::string(64, 'a')};
    auto second = first;
    second.fingerprint.assign(64, 'b');
    auto third = first;
    third.fingerprint.assign(64, 'c');
    InventoryRevision revision;
    revision.identity = "test";
    revision.cell.source = first.source;
    revision.cell.member = first.member;
    revision.cell.cell = "TEST";
    revision.status = InventoryStatus::prepared;
    revision.generationManifest = "dataset-generations/test.manifest";
    ChartDataset cell;
    cell.metadata.cell = "TEST";
    const OGRPoint position(0, 0);
    cell.features.push_back(feature("mark", "Original seamark", &position));
    const auto stage = [&](const DatasetVersionRef& version) {
        writer.stage(version, cell);
        revision.cell.fingerprint = version.fingerprint;
    };

    {
        sqlite3* connection{};
        const auto opened = sqlite3_open_v2(authority.c_str(), &connection, SQLITE_OPEN_READWRITE, nullptr);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> inventoryWriter(connection, sqlite3_close);
        require(opened == SQLITE_OK && sqlite3_exec(inventoryWriter.get(), "BEGIN IMMEDIATE", nullptr, nullptr,
                                                   nullptr) == SQLITE_OK,
                "could not reserve independent inventory writer");
        stage(first);
    }
    require(reader.search({}).empty() && beforeBind.search({}).empty() &&
            !beforeBind.feature(first.source, first.member, "mark") &&
            !beforeBind.metadata(first.source, first.member),
            "an unpublished dataset leaked into an existing feature connection");
    require(beforeBind.metadata(first).has_value(), "a pinned prepublication read stopped seeing staged rows");
    require(inventory.activateGeneration(revision, 0), "initial generation could not be activated");
    const auto initial = inventory.active("installed", "test")->publication;
    {
        auto other = revision;
        other.identity = "other";
        other.cell.fingerprint = std::string(64, 'd');
        other.cell.source = "other.zip";
        const CoveragePartSource coverage{};
        const InventoryStore::Activation group[]{{other, 0, coverage, {}}, {revision, 0, coverage, {}}};
        require(!inventory.activateGroup(group) && !inventory.active("installed", "other") &&
                inventory.active("installed", "test")->publication == initial,
                "Conflict in the last chart published a partial inventory group");
    }
    const auto installed = reader.search({});
    const auto observed = beforeBind.search({});
    require(installed.size() == 1 && installed.front().datasetVersion() == first &&
            observed.size() == 1 && observed.front().datasetVersion() == first, "first generation did not activate");

    cell.features.front() = feature("mark", "Replacement seamark", &position);
    stage(second);
    const FeatureStore restarted(index, FeatureStore::Mode::readOnly);
    require(restarted.search({}).front().datasetVersion() == first, "reopening exposed interrupted publication");
    require(!inventory.activateGeneration(revision, 0), "a superseded job activated a replacement");
    std::stop_source stopped;
    stopped.request_stop();
    try {
        static_cast<void>(inventory.activateGeneration(revision, initial, stopped.get_token()));
    } catch (const std::runtime_error&) {
    }
    require(reader.search({}).front().datasetVersion() == first, "canceled activation hid the previous generation");
    require(inventory.activateGeneration(revision, initial), "replacement generation did not activate");
    require(reader.search({}).front().datasetVersion() == second, "replacement head and features diverged");
    require(reader.record(first, {RecordKind::feature, "mark", "ACHARE"}).has_value(),
            "activation invalidated a pinned feature");
    writer.collectRetired(first.fingerprint);
    require(reader.metadata(first).has_value(), "collector removed a retained rollback generation");

    stage(third);
    const auto replacement = inventory.active("installed", "test")->publication;
    require(inventory.activateGeneration(revision, replacement), "third generation could not be activated");
    FeatureStore collector(index, FeatureStore::Mode::maintenance);
    require(collector.collectRetired(first.fingerprint) && !reader.metadata(first).has_value() &&
            reader.metadata(second).has_value() &&
            reader.search({}).front().datasetVersion() == third, "collector removed a live generation or kept retired rows");

    // A retained OSEA head has valid bytes but belongs to an obsolete public
    // product. It cannot obscure other providers or block a fresh download.
    revision.identity = "openseamap:b5_0_0";
    revision.cell.provider = ChartProvider::openseamap;
    revision.cell.cell = "b5_0_0";
    revision.cell.source = "/test/tiles.pack";
    revision.cell.member = "b5_0_0.osea";
    revision.cell.coverage = {{0, 0, .25, .25}};
    revision.standard = "osea-v6-shared";
    revision.generationManifest = "dataset-generations/obsolete.manifest";
    DatasetVersionRef tile{revision.cell.source.string(), revision.cell.member, std::string(64, 'd')};
    cell.metadata.cell = revision.cell.cell;
    stage(tile);
    require(inventory.activateGeneration(revision, 0), "could not stage obsolete product fixture");
    const auto community = [&] {
        return inventory.candidates("installed", {0, 0, 1, 1}, ChartProvider::openseamap);
    };
    require(!inventory.active("installed", revision.identity) && community().empty() &&
            inventory.installedGenerations().size() == 1 && reader.search({}).size() == 1 &&
            reader.search({}).front().datasetVersion() == third &&
            !reader.metadata(tile.source, tile.member), "obsolete OSEA entered search or offline selection");
    tile.fingerprint.assign(64, 'e');
    revision.standard = "osea-v7";
    revision.generationManifest = "dataset-generations/current.manifest";
    stage(tile);
    require(inventory.activateGeneration(revision, 0) && community().size() == 1 &&
            inventory.installedGenerations().size() == 2 && reader.search({}).size() == 2 &&
            reader.metadata(tile.source, tile.member).has_value() &&
            !inventory.rollback("installed", revision.identity, tile.fingerprint),
            "new OSEA installation failed or allowed rollback to the old format");
}

void testReplayBudget(const std::filesystem::path& path) {
    using namespace chart;
    const DatasetVersionRef version{"local", "cell", "edition"};
    FeatureStore(path).replace(version.source, version.member, version.fingerprint, completeDataset());
    constexpr auto MiB = 1024 * 1024;
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.cpuBytes = 4 * MiB, .temporaryBytes = MiB});
    FeatureStore reader(path, FeatureStore::Mode::readOnly, {.resources = resources});
    const auto records = reader.records(version, {}, 512);
    require(records.has_value(), "no generation for replay accounting");
    const auto inUse = [&] {
        return resources->snapshot().bytes[static_cast<std::size_t>(ResourceKind::featureIndex)];
    };
    const auto initial = inUse();
    // Leave enough space for the page cache alone. The statements and dictionary must also fit.
    auto held = resources->tryReserve(ResourceKind::featureIndex, 3 * MiB - initial - 512 * 1024);
    require(held.has_value(), "cannot constrain the replay fixture");
    bool rejected = false;
    std::size_t callbacks{};
    try { records->replay([&](const ChartFeature&) { ++callbacks; }); }
    catch (const ResourcePressure&) { rejected = true; }
    require(rejected && callbacks == 0, "capped replay delivered records before reserving its workspace");
    held.reset();
    std::size_t during{}, decompressing{};
    const auto decompression = [&] {
        return resources->snapshot().bytes[static_cast<std::size_t>(ResourceKind::decompression)];
    };
    records->replay([&](const ChartFeature&) {
        during = inUse();
        decompressing = decompression();
    });
    require(during == initial + (512 + 96) * 1024 + feature_model_codec::Extensions::capacity && inUse() == initial,
            "replay did not charge and release one capped reader");
    // The first compressed payload also charges the reader's decompressor.
    const auto compressed = [&] {
        auto db = sqlite::open(path.c_str(), SQLITE_OPEN_READONLY);
        sqlite::Statement row(db.get(), "SELECT count(*) FROM dataset_record WHERE substr(payload, 1, 1) >= x'80'");
        require(row.row(), "count compressed payloads");
        return row.integer(0);
    }();
    require(compressed > 0 && decompressing == feature_payload::Decompressor::heapBytes() +
            feature_payload::sharedDecompressionBytes() && decompression() == 0,
            "replay did not charge and release its payload decompressor");
}

void testPackedRecords() {
    using namespace chart;
    using namespace chart::feature_model_codec;
    ChartFeature input;
    for (storage::Symbol id = 128; id <= 190; ++id) {
        input.attributes.emplace_back("name", std::string(storage::spelling(id)));
    }
    input.attributes.emplace_back("height", 2.5);
    input.attributes.emplace_back("depth", std::nextafter(2.5, 3.0));
    const auto payload = encode(input);
    ChartFeature output;
    decode(output, payload);
    require(std::ranges::equal(output.attributes, input.attributes, [](const auto& a, const auto& b) {
        return a.value() == b.value();
    }), "Direct symbol or exact floating-point attribute changed");

    serde::Writer packed(packed_geometry::maxBytes);
    const auto line = [](double first) {
        serde::Writer wkb(1024);
        wkb.byte(1);
        wkb.fixed(std::uint32_t{2});
        wkb.fixed(std::uint32_t{3});
        for (double lon : {first, -179.9999999, -179.9999998}) {
            wkb.fixed(lon);
            wkb.fixed(35.1234567);
        }
        return std::move(wkb).take();
    };
    const auto wkb = line(179.9999999);
    require(packed_geometry::pack(wkb, packed) && packed_geometry::unpack(packed.data(), wkb.size()) == wkb,
            "Date line E7 deltas changed WKB bits");
    for (std::size_t n = 0; n < packed.data().size(); ++n) {
        bool rejected = false;
        try { (void)packed_geometry::unpack(serde::View(packed.data()).first(n), wkb.size()); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "Truncated E7 coordinates accepted");
    }
    require(!packed_geometry::pack(line(-0.0), packed) && !packed_geometry::pack(line(1.00000001), packed),
            "Packing would have rounded binary64 coordinates");
}

// Schema 11 packs points, soundings and multipart lines and areas. Every
// coordinate, and every height, must restore to the same binary64 value.
void testExtendedPacking() {
    using namespace chart;
    namespace packing = packed_geometry;
    const auto e7 = [](std::int64_t value) { return static_cast<double>(value) / 1e7; };
    const auto soundings = [&](std::initializer_list<double> heights) {
        serde::Writer wkb(1024);
        wkb.byte(1);
        wkb.fixed(packing::multiPointZ);
        wkb.fixed(static_cast<std::uint32_t>(heights.size()));
        std::int64_t x = -1'234'567'891;
        for (const double z : heights) {
            wkb.byte(1);
            wkb.fixed(packing::pointZ);
            wkb.fixed(e7(x += 12'345));
            wkb.fixed(e7(456'789'012 - x / 1000));
            wkb.fixed(z);
        }
        return std::move(wkb).take();
    };
    serde::Writer packed(packing::maxBytes);
    const auto sounding = soundings({12.3, 4.56, 0.0, 7.0, -1.25, 1000.125, 4.56});
    require(!packing::pack(sounding, packed), "schema 10 packing accepted soundings");
    require(packing::pack(sounding, packed, true) && packed.data().size() < sounding.size() / 3 &&
            packing::unpack(packed.data(), static_cast<std::int64_t>(sounding.size())) == sounding,
            "soundings did not pack to exact E7 positions and decimal heights");
    for (std::size_t n = 0; n < packed.data().size(); ++n) {
        bool rejected = false;
        try { (void)packing::unpack(serde::View(packed.data()).first(n), static_cast<std::int64_t>(sounding.size())); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "truncated soundings accepted");
    }
    // Heights a decimal exponent cannot restore exactly stay in WKB.
    for (const double height : {-0.0, 0.12345, 1e300, std::numeric_limits<double>::quiet_NaN()}) {
        require(!packing::pack(soundings({1.5, height}), packed, true), "a sounding height would have changed");
    }

    OGRMultiLineString lines;
    OGRLineString first, second;
    first.addPoint(e7(31'000'001), e7(-4'200'000));
    first.addPoint(e7(31'000'101), e7(-4'200'333));
    first.addPoint(e7(31'000'777), e7(-4'200'999));
    second.addPoint(e7(31'100'001), e7(-4'300'000));
    second.addPoint(e7(31'100'002), e7(-4'300'001));
    lines.addGeometry(&first);
    lines.addGeometry(&second);
    OGRMultiPolygon areas;
    OGRPolygon area;
    OGRLinearRing ring;
    for (const auto& [x, y] : {std::pair{1, 2}, {5, 2}, {5, 9}, {1, 2}})
        ring.addPoint(e7(x * 1'000'003), e7(y * 999'983));
    area.addRing(&ring);
    areas.addGeometry(&area);
    areas.addGeometry(&area);
    OGRMultiPoint points;
    OGRPoint one(e7(100'000'000), e7(-1)), two(e7(100'000'017), e7(3));
    points.addGeometry(&one);
    points.addGeometry(&two);
    for (const OGRGeometry* geometry : std::initializer_list<const OGRGeometry*>{&lines, &areas, &points}) {
        const auto wkb = feature("multi", {}, geometry).geometry;
        require(!packing::pack(wkb, packed), "schema 10 packing accepted a multipart shape");
        require(packing::pack(wkb, packed, true) &&
                packing::unpack(packed.data(), static_cast<std::int64_t>(wkb.size())) == wkb,
                "a multipart shape did not restore its WKB");
    }
}

// Features repeat the coordinates of the edges listed before them. An
// edge-referenced record must restore the feature's packed bytes and WKB.
void testEdgeReferences() {
    using namespace chart;
    namespace packing = packed_geometry;
    const auto e7 = [](std::int64_t value) { return static_cast<double>(value) / 1e7; };
    using Points = std::vector<std::pair<std::int64_t, std::int64_t>>;
    const auto run = [](std::int64_t x, std::int64_t y, std::int64_t dx, std::int64_t dy, int n) {
        Points points;
        for (int i = 0; i < n; ++i) points.emplace_back(x + i * dx + (i * i * 7) % 13, y + i * dy - (i * 5) % 11);
        return points;
    };
    const auto join = [](Points a, const Points& b) {
        a.insert(a.end(), b.begin() + 1, b.end());
        return a;
    };
    const auto reversed = [](Points points) {
        std::ranges::reverse(points);
        return points;
    };
    const auto wkb = [&](const Points& points) {
        OGRLineString line;
        for (const auto& [x, y] : points) line.addPoint(e7(x), e7(y));
        return feature("line", {}, &line).geometry;
    };
    const auto pack = [](const serde::Buffer& geometry) {
        serde::Writer packed(packing::maxBytes);
        require(packing::pack(geometry, packed, true), "test edge did not pack");
        return std::move(packed).take();
    };
    auto a = run(50'000'001, 500'000'000, 1234, 517, 24);
    auto b = run(a.back().first, a.back().second, -321, 1777, 31);
    b.front() = a.back();
    auto c = run(b.back().first, b.back().second, 77, -1999, 18);
    c.front() = b.back();
    c.back() = a.front();
    const auto other = run(49'000'000, 490'000'000, 1000, 1000, 12);
    const std::vector<serde::Buffer> edges{pack(wkb(a)), pack(wkb(b)), pack(wkb(c)), pack(wkb(other))};
    packing::EdgeIndex index;
    for (std::size_t i = 0; i < edges.size(); ++i) index.add(static_cast<std::int64_t>(i), edges[i]);
    require(index.bytes() > 0 && index.bytes() <= packing::EdgeIndex::maxHeapBytes(), "edge index outgrew its bound");
    std::vector<packing::detail::Point> points;
    const auto edge = [&](std::int64_t ordinal, std::size_t limit) -> std::span<const packing::detail::Point> {
        if (ordinal < 0 || static_cast<std::size_t>(ordinal) >= edges.size()) throw std::runtime_error("no edge");
        if (!packing::detail::line(edges[static_cast<std::size_t>(ordinal)], points, limit)) points.clear();
        return points;
    };
    serde::Writer referenced(packing::maxBytes), check(packing::maxBytes), restored(packing::maxBytes);
    OGRPolygon polygon;
    OGRLinearRing ring;
    for (const auto& [x, y] : join(join(a, b), c)) ring.addPoint(e7(x), e7(y));
    polygon.addRing(&ring);
    // Literal points around an edge.
    auto mixed = run(a.front().first - 9000, a.front().second, 3000, 1, 4);
    mixed.insert(mixed.end(), a.begin(), a.end());
    mixed.emplace_back(1, 2);
    const auto rejects = [&](serde::View stored, std::int64_t ordinal, const auto& lookup) {
        try {
            return !packing::restoreEdges(stored, ordinal, lookup, restored);
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    for (const auto& geometry : {wkb(join(a, b)), wkb(reversed(join(a, b))), feature("area", {}, &polygon).geometry,
                                 wkb(mixed)}) {
        const auto packed = pack(geometry);
        require(index.reference(packed, 7, referenced, check) && referenced.data().front() == packing::edgeMarker &&
                referenced.data().size() < packed.size(), "a feature did not reference its edges");
        require(packing::restoreEdges(referenced.data(), 7, edge, restored) && restored.data() == packed &&
                packing::restoreEdges<true>(referenced.data(), 7, edge, restored) && restored.data() == geometry,
                "an edge-referenced feature changed its coordinates");
        for (std::size_t n = 0; n < referenced.data().size(); ++n) {
            require(rejects(serde::View(referenced.data()).first(n), 7, edge),
                    "a truncated edge-referenced feature was accepted");
        }
        // Records only reference edges before them, and the same edges.
        require(rejects(referenced.data(), 1, edge), "a record referenced a later edge");
        const auto shifted = [&](std::int64_t ordinal, std::size_t limit) { return edge((ordinal + 1) % 4, limit); };
        require(rejects(referenced.data(), 7, shifted), "a record accepted another edge");
    }
    // A later edge must continue from the last restored point.
    require(index.reference(pack(wkb(join(a, b))), 7, referenced, check), "a feature did not reference two edges");
    std::vector<packing::detail::Point> moved;
    const auto disconnected = [&](std::int64_t ordinal, std::size_t limit) -> std::span<const packing::detail::Point> {
        const auto line = edge(ordinal, limit);
        if (ordinal != 1) return line;
        moved.assign(line.begin(), line.end());
        for (auto& point : moved) ++point[0];
        return moved;
    };
    require(rejects(referenced.data(), 7, disconnected), "a disconnected edge was accepted");
    require(!index.reference(pack(wkb(run(10, 10, 999, 999, 30))), 7, referenced, check) &&
            !index.reference(edges[0], 3, referenced, check), "a record referenced edges it does not repeat");
    index.clear();
    require(index.bytes() == 0, "a cleared edge index kept its heap");
}

// Payloads compress with a fixed dictionary into a frame that records only
// their size. Incompressible and large payloads remain as they are.
void testPayloadCompression() {
    using namespace chart;
    namespace payloads = feature_payload;
    static_assert(feature_model_codec::modelVersion < payloads::compressedFlag);
    ChartFeature record;
    record.sourceType = "DEPARE";
    record.attributes = {{"depthRangeMinimumValue", 5.5}, {"depthRangeMaximumValue", 10.0},
                         {"featureName", std::string("Harbour Approach")}};
    record.sourceAttributes = {{"DRVAL1", 5.5}, {"DRVAL2", 10.0}, {"SCAMIN", std::int64_t{89'999}},
                               {"SORDAT", std::string("20240115")}, {"SORIND", std::string("US,US,graph,Chart 12345")}};
    const auto payload = feature_model_codec::encode(record);
    payloads::Compressor compressor;
    payloads::Decompressor decompressor;
    require(payloads::dictionaryFor("osea:LandArea") == payloads::Dictionary::osea &&
            payloads::dictionaryFor("DEPARE") == payloads::Dictionary::s57, "payload dictionary choice changed");
    const auto stored = compressor.store(payload, payloads::Dictionary::s57);
    const serde::Buffer frame(stored.begin(), stored.end());
    require(payloads::compressed(frame) && frame.front() == (payloads::compressedFlag | 1) &&
            frame.size() < payload.size() && std::ranges::equal(decompressor.load(frame), payload),
            "a model payload did not compress with its dictionary");
    require(std::ranges::equal(decompressor.load(payload), payload), "a plain payload changed when read");
    for (std::size_t n = 0; n < frame.size(); ++n) {
        bool rejected = false;
        try { (void)decompressor.load(serde::View(frame).first(n)); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected || n == 0, "a truncated payload frame was accepted");
    }
    for (const std::uint8_t marker : {std::uint8_t{0x80}, std::uint8_t{0x83}, std::uint8_t{0xff}}) {
        auto changed = frame;
        changed.front() = marker;
        bool rejected = false;
        try { (void)decompressor.load(changed); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "a payload frame with an unknown dictionary was accepted");
    }
    // A stored payload is one frame. An empty frame or a byte after it is invalid.
    for (const auto& tail : {serde::Buffer{0x20, 0x00, 0x01, 0x00, 0x00}, serde::Buffer{0x00}}) {
        auto changed = frame;
        changed.insert(changed.end(), tail.begin(), tail.end());
        bool rejected = false;
        try { (void)decompressor.load(changed); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "a payload with bytes after its frame was accepted");
    }
    std::uint64_t state = 0x243f6a8885a308d3ULL;
    const auto noise = [&](std::size_t size) {
        serde::Buffer bytes(size);
        for (auto& byte : bytes) byte = static_cast<std::uint8_t>((state = packed_geometry::detail::mix(state)) >> 56);
        bytes.front() = feature_model_codec::modelVersion;
        return bytes;
    };
    serde::Buffer repeated;
    while (repeated.size() + payload.size() <= payloads::maxBytes)
        repeated.insert(repeated.end(), payload.begin(), payload.end());
    for (const auto& large : {noise(payloads::maxBytes), repeated}) {
        const auto view = compressor.store(large, payloads::Dictionary::osea);
        require(compressor.bytes() <= payloads::Compressor::maxHeapBytes(), "the payload compressor outgrew its bound");
        require(std::ranges::equal(decompressor.load(view), large), "a 64 KiB payload changed");
    }
    require(payloads::compressed(compressor.store(repeated, payloads::Dictionary::s57)),
            "a repetitive payload did not compress");
    for (const auto& kept : {noise(6), noise(1000), noise(payloads::maxBytes + 1)}) {
        const auto view = compressor.store(kept, payloads::Dictionary::s57);
        require(view.data() == kept.data() && view.size() == kept.size(),
                "an incompressible or oversized payload was not kept");
    }
    compressor.release();
    require(compressor.bytes() == 0, "a released payload compressor kept its heap");
}

// OSEA boundaries repeat runs of their owner's rings. Schema 10 stores
// them by ring and position. Every reader must return the original WKB.
void testDerivedBoundaries(const std::filesystem::path& root) {
    using namespace chart;
    namespace packing = packed_geometry;
    std::filesystem::create_directories(root);
    using Points = std::initializer_list<std::pair<double, double>>;
    const auto ring = [](Points points) {
        OGRLinearRing result;
        for (const auto& [x, y] : points) result.addPoint(x, y);
        return result;
    };
    const auto line = [](Points points) {
        OGRLineString result;
        for (const auto& [x, y] : points) result.addPoint(x, y);
        return result;
    };
    const auto wkb = [](const OGRGeometry& geometry) { return feature("wkb", {}, &geometry).geometry; };
    const auto pack = [](const serde::Buffer& wkb) {
        serde::Writer packed(packing::maxBytes);
        require(packing::pack(wkb, packed), "test geometry did not pack");
        return std::move(packed).take();
    };
    OGRPolygon island;
    auto shore = ring({{3.1000001, 40.1}, {3.2, 40.1000002}, {3.2, 40.2}, {3.15, 40.25}, {3.1000001, 40.2},
                       {3.1000001, 40.1}});
    auto lake = ring({{3.12, 40.12}, {3.18, 40.12}, {3.18, 40.18}, {3.12, 40.12}});
    island.addRing(&shore);
    island.addRing(&lake);
    OGRPolygon rock;
    auto reef = ring({{4, 41}, {4.1, 41}, {4.1, 41.1}, {4, 41}});
    rock.addRing(&reef);
    OGRGeometryCollection owners;
    owners.addGeometry(&island);
    owners.addGeometry(&rock);
    // Across the closing point, a reversed full lake and the second polygon.
    auto across = line({{3.1000001, 40.2}, {3.1000001, 40.1}, {3.2, 40.1000002}});
    auto reversed = line({{3.18, 40.18}, {3.18, 40.12}, {3.12, 40.12}, {3.18, 40.18}});
    auto outlying = line({{4.1, 41.1}, {4, 41}});
    OGRGeometryCollection edges;
    edges.addGeometry(&across);
    edges.addGeometry(&reversed);
    edges.addGeometry(&outlying);
    const auto ownerWkb = wkb(owners), edgeWkb = wkb(edges);
    const auto ownerPacked = pack(ownerWkb), edgePacked = pack(edgeWkb);
    serde::Writer derived(packing::maxBytes);
    require(packing::derive(edgePacked, ownerPacked, derived) && derived.data().front() == packing::derivedMarker &&
            derived.data().size() < edgePacked.size() / 2, "boundary runs were not derived from the owner rings");
    const auto restored = packing::restore(derived.data(), ownerPacked);
    require(restored == edgePacked && packing::unpack(restored, static_cast<std::int64_t>(edgeWkb.size())) == edgeWkb,
            "derived boundary changed its coordinates");
    for (std::size_t n = 0; n < derived.data().size(); ++n) {
        bool rejected = false;
        try { (void)packing::restore(serde::View(derived.data()).first(n), ownerPacked); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "truncated derived boundary accepted");
    }
    bool rejected = false;
    try { (void)packing::restore(derived.data(), pack(wkb(rock))); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "derived boundary accepted an owner without its rings");
    // Skipped vertices, a vertex off the rings and points are not runs.
    for (const auto& stray : {wkb(line({{3.1000001, 40.1}, {3.2, 40.2}})), wkb(OGRPoint(3.2, 40.2)),
                              wkb(line({{3.15, 40.25}, {3.2, 40.2}, {3.2, 40.1000002}, {3.1, 40.1}}))}) {
        require(!packing::derive(pack(stray), ownerPacked, derived), "a line that is not a ring run was derived");
    }

    auto parent = feature("island", "Isla Derivada", &owners);
    parent.sourceType = "osea:LandArea";
    parent.type = "LandArea";
    auto coast = parent;
    coast.sourceId += "/boundary";
    coast.sourceType = "osea:boundary";
    coast.type = "Coastline";
    const auto edgeRecord = feature("edge", {}, &edges);
    coast.geometry = edgeRecord.geometry;
    coast.bounds = edgeRecord.bounds;
    auto other = feature("rock", "Roca", &rock);
    other.sourceType = "osea:LandArea";
    other.type = "LandArea";
    auto unmatched = other;
    unmatched.sourceId += "/boundary";
    unmatched.sourceType = "osea:boundary";
    unmatched.type = "Coastline";
    // Shares the rock's fields but leaves its ring.
    auto spur = line({{4.05, 41.05}, {4.1, 41.1}});
    const auto strayRecord = feature("stray", {}, &spur);
    unmatched.geometry = strayRecord.geometry;
    unmatched.bounds = strayRecord.bounds;
    auto reference = feature("reference", "Isla Derivada", &edges);
    reference.type = "Reference";
    ChartDataset cell;
    cell.metadata.cell = "DERIVED";
    cell.features = {parent, coast, other, unmatched, reference};

    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    const auto derivedRows = [](const std::filesystem::path& file) {
        auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READONLY);
        sqlite::Statement row(db.get(), "SELECT count(*) FILTER (WHERE wkb_bytes < 0), "
                                        "(SELECT user_version FROM pragma_user_version) FROM dataset_record");
        require(row.row(), "count derived boundaries");
        return std::array{row.integer(0), row.integer(1)};
    };
    // Staged generations are not visible to the catalogue-wide lookups.
    const auto check = [&](FeatureStore& store, const DatasetVersionRef& version, bool visible) {
        requireSameDataset(cell, store.dataset(version).value());
        const auto subset = store.subset(version, {3.11, 40.11, 3.19, 40.19});
        require(subset && std::ranges::any_of(subset->features, [&](const ChartFeature& record) {
            return record.sourceId == coast.sourceId && record.geometry == coast.geometry;
        }), "exact spatial query missed a derived boundary");
        std::size_t visited = 0;
        require(store.visitVersionSpatialRecords(version, {3.11, 40.11, 3.19, 40.19}, {},
            [&](std::size_t, const ChartFeature& record) {
                visited += record.sourceId == coast.sourceId && record.geometry == coast.geometry;
            }) && visited == 1, "version spatial scan changed a derived boundary");
        if (!visible) return;
        const auto stored = store.feature(version.source, version.member, coast.sourceId);
        require(stored && stored->geometry == coast.geometry, "derived boundary feature lost its geometry");
        std::size_t candidates = 0;
        (void)store.visitSpatialCandidates({3.11, 40.11, 3.19, 40.19}, "Coastline", {}, 16, [](const auto&) {},
            [&](const IndexedFeature& item) {
                candidates += item.summary.sourceId == coast.sourceId && std::ranges::equal(item.geometry, coast.geometry);
                return true;
            });
        require(candidates == 1, "spatial candidate scan changed a derived boundary");
        const auto near = store.nearby(3.16, 40.16, 5, "Coastline");
        const auto far = store.nearby(3.16, 40.16, 5, "Reference");
        require(near.size() == 1 && far.size() == 1 && near.front().distanceNm == far.front().distanceNm,
                "nearby distance changed for a derived boundary");
    };

    // Unmanaged writes stream, parallel managed writes queue encoded rows.
    const DatasetVersionRef plain{"osea", "tile", "1"};
    {
        FeatureStore store(root / "stream.sqlite");
        store.replace(plain.source, plain.member, plain.fingerprint, cell);
        check(store, plain, true);
    }
    require(derivedRows(root / "stream.sqlite") == std::array<sqlite3_int64, 2>{1, 11},
            "schema 11 did not derive exactly the matching boundary");
    const DatasetVersionRef managed{"osea", "tile", std::string(64, 'd')};
    std::optional<std::uint64_t> order;
    {
        FeatureStore writer(root / "queued.sqlite", FeatureStore::Mode::readWrite,
                            {.inventory = authority, .parallelEncoding = true});
        writer.bindInventory(authority);
        require(writer.stage(managed, chartRecords(cell)) == FeatureStore::StageResult::written, "stage derived cell");
        check(writer, managed, false);
        order = writer.managedRecordOrder(managed);
    }
    require(derivedRows(root / "queued.sqlite")[0] == 1, "queued encoding did not derive the boundary");

    // A schema 9 store stays readable by earlier releases.
    const auto prior = root / "schema-9.sqlite";
    { FeatureStore fresh(prior); }
    {
        auto db = sqlite::open(prior.c_str(), SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(), "PRAGMA user_version=9");
    }
    {
        FeatureStore writer(prior, FeatureStore::Mode::readWrite, {.inventory = authority, .parallelEncoding = true});
        writer.bindInventory(authority);
        require(writer.stage(managed, chartRecords(cell)) == FeatureStore::StageResult::written, "stage schema 9 cell");
        check(writer, managed, false);
        require(writer.managedRecordOrder(managed) == order, "derived boundaries changed the record order");
    }
    require(derivedRows(prior) == std::array<sqlite3_int64, 2>{0, 9}, "schema 9 store gained derived rows");
}

// S-57 features repeat their edges, which precede them in the cell, and
// soundings are 3D points. Schema 11 stores them compactly and compresses
// payloads. Every reader must return the original records.
void testCompactForms(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    fs::create_directories(root);
    const auto e7 = [](std::int64_t value) { return static_cast<double>(value) / 1e7; };
    using Points = std::vector<std::pair<std::int64_t, std::int64_t>>;
    const auto run = [](std::pair<std::int64_t, std::int64_t> from, std::int64_t dx, std::int64_t dy, int n) {
        Points points;
        for (int i = 0; i < n; ++i)
            points.emplace_back(from.first + i * dx + (i * i * 7) % 13, from.second + i * dy - (i * 5) % 11);
        return points;
    };
    const auto line = [&](const Points& points) {
        OGRLineString result;
        for (const auto& [x, y] : points) result.addPoint(e7(x), e7(y));
        return result;
    };
    auto a = run({-704'000'001, 415'000'000}, 1234, 517, 40);
    auto b = run(a.back(), -321, 1777, 50);
    auto c = run(b.back(), 77, -1999, 30);
    c.back() = a.front();
    ChartDataset cell;
    cell.metadata.cell = "US5EDGES";
    cell.metadata.sourceAttributes = {{"DSID_EDTN", std::string("4")}};
    for (const auto& [id, points] : {std::pair{"Edge:1", &a}, {"Edge:2", &b}, {"Edge:3", &c}}) {
        const auto geometry = line(*points);
        auto& edge = cell.features.emplace_back(feature(id, {}, &geometry));
        edge.kind = RecordKind::spatial;
        edge.sourceType = "Edge";
        edge.type = "Edge";
        edge.attributes.clear();
        edge.sourceAttributes = {{"POSACC", 10.0}, {"QUAPOS", std::int64_t{1}}};
    }
    const auto add = [&](const char* id, const char* sourceType, const char* type, const OGRGeometry& geometry) {
        auto& record = cell.features.emplace_back(feature(id, std::string("Compact ") + id, &geometry));
        record.sourceType = sourceType;
        record.type = type;
        record.sourceAttributes.emplace_back("SORDAT", std::string("20190415"));
        record.sourceAttributes.emplace_back("SORIND", std::string("US,US,graph,Chart 13218"));
        record.sourceAttributes.emplace_back("INFORM", std::string("Surveyed by launch, see chart notes"));
        for (const auto* edge : {"Edge:1", "Edge:2", "Edge:3"})
            record.links.push_back({RecordKind::spatial, {}, edge, "1", "1"});
    };
    Points joined = a;
    joined.insert(joined.end(), b.begin() + 1, b.end());
    const auto contour = line(joined);
    add("contour", "DEPCNT", "DepthContour", contour);
    std::ranges::reverse(joined);
    const auto reversed = line(joined);
    add("reversed", "COALNE", "Coastline", reversed);
    OGRPolygon area;
    OGRLinearRing ring;
    for (const auto* points : {&a, &b, &c})
        for (std::size_t i = points == &a ? 0 : 1; i < points->size(); ++i)
            ring.addPoint(e7((*points)[i].first), e7((*points)[i].second));
    area.addRing(&ring);
    add("area", "DEPARE", "DepthArea", area);
    OGRMultiPoint soundings;
    for (int i = 0; i < 40; ++i) {
        OGRPoint sounding(e7(a[i].first + 200), e7(a[i].second - 300), (i * 37 % 200) / 10.0);
        soundings.addGeometry(&sounding);
    }
    add("soundings", "SOUNDG", "Sounding", soundings);
    const auto topmark = OGRPoint(e7(a[7].first), e7(a[7].second));
    add("buoy", "BOYLAT", "LateralBuoy", topmark);
    const FeatureQueryExtent extent{-71, 41, -70, 42};

    const auto rows = [](const fs::path& file) {
        auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READONLY);
        sqlite::Statement row(db.get(), R"sql(
            SELECT count(*) FILTER (WHERE substr(geometry, 1, 1) = x'03'),
                   count(*) FILTER (WHERE substr(payload, 1, 1) >= x'80'),
                   count(*) FILTER (WHERE ordinal = 6 AND wkb_bytes > 0),
                   (SELECT user_version FROM pragma_user_version)
            FROM dataset_record
        )sql");
        require(row.row(), "count compact rows");
        return std::array{row.integer(0), row.integer(1), row.integer(2), row.integer(3)};
    };
    const auto same = [](const ChartFeature& left, const ChartFeature& right) {
        return left.sourceId == right.sourceId && left.geometry == right.geometry &&
               sameAttributes(left.attributes, right.attributes) &&
               sameAttributes(left.sourceAttributes, right.sourceAttributes);
    };
    const auto check = [&](FeatureStore& store, const DatasetVersionRef& version, bool visible) {
        requireSameDataset(cell, store.dataset(version).value());
        std::size_t replayed = 0;
        store.records(version)->replay([&](const ChartFeature& record) {
            require(same(record, cell.features[replayed++]), "record replay changed a compact record");
        });
        require(replayed == cell.features.size(), "record replay missed a compact record");
        for (std::size_t i = 0; i < cell.features.size(); ++i) {
            const auto record = store.recordAtOrdinal(version, i);
            require(record && same(*record, cell.features[i]), "an ordinal lookup changed a compact record");
            const auto inspected = store.inspect(version, i, std::nullopt, 1U << 20);
            require(inspected && inspected->record && !inspected->record->geometryOmitted &&
                    same(inspected->record->feature, cell.features[i]), "inspection changed a compact record");
        }
        // Spatial reads return each expected record once.
        const auto subset = store.subset(version, extent);
        require(subset && subset->features.size() == cell.features.size() &&
                std::ranges::all_of(cell.features, [&](const ChartFeature& expected) {
                    return std::ranges::count_if(subset->features, [&](const ChartFeature& record) {
                        return same(record, expected);
                    }) == 1;
                }), "a spatial subset changed a compact record");
        std::vector<std::size_t> visits(cell.features.size());
        require(store.visitVersionSpatialRecords(version, extent, {}, [&](std::size_t ordinal, const ChartFeature& record) {
            require(ordinal < cell.features.size() && same(record, cell.features[ordinal]),
                    "a version spatial scan changed a compact record");
            ++visits[ordinal];
        }) && visits == std::vector<std::size_t>{0, 0, 0, 1, 1, 1, 1, 1},
                "a version spatial scan did not visit each compact feature once");
        if (!visible) return;
        for (const auto* id : {"contour", "reversed", "area", "soundings", "buoy"}) {
            const auto stored = store.feature(version.source, version.member, id);
            require(stored && std::ranges::any_of(cell.features, [&](const ChartFeature& expected) {
                return expected.sourceId == id && std::ranges::equal(expected.geometry, stored->geometry);
            }), "a feature lookup changed a compact geometry");
        }
        std::size_t candidates = 0;
        (void)store.visitSpatialCandidates(extent, "DepthContour", {}, 16, [](const auto&) {},
            [&](const IndexedFeature& item) {
                candidates += item.summary.sourceId == "contour" &&
                              std::ranges::equal(item.geometry, cell.features[3].geometry);
                return true;
            });
        const auto near = store.nearby(e7(b[10].first), e7(b[10].second), 1, "DepthContour");
        require(candidates == 1 && near.size() == 1 && near.front().distanceNm < 1e-6,
                "a spatial candidate or nearby query changed an edge-referenced geometry");
    };

    // Unmanaged writes stream, parallel managed writes queue encoded rows.
    const DatasetVersionRef plain{"enc", "US5EDGES", "1"};
    {
        FeatureStore store(root / "stream.sqlite");
        store.replace(plain.source, plain.member, plain.fingerprint, cell);
        check(store, plain, true);
    }
    require(rows(root / "stream.sqlite") == std::array<sqlite3_int64, 4>{3, 5, 1, 11},
            "a streamed cell did not reference edges, pack soundings and compress payloads");
    {
        // Scans release their edge cache. The decompressor stays with the connection.
        auto resources = std::make_shared<ResourceManager>();
        const auto bytes = [&](ResourceKind kind) { return resources->snapshot().bytes[static_cast<std::size_t>(kind)]; };
        FeatureStore store(root / "stream.sqlite", FeatureStore::Mode::readOnly, {.resources = resources});
        const auto cache = bytes(ResourceKind::featureIndex);
        check(store, plain, true);
        const auto peak = resources->snapshot().peakBytes[static_cast<std::size_t>(ResourceKind::featureIndex)];
        require(peak > cache && bytes(ResourceKind::featureIndex) == cache && bytes(ResourceKind::decompression) ==
                feature_payload::Decompressor::heapBytes() + feature_payload::sharedDecompressionBytes(),
                "compact scans did not charge and release their edge cache or kept no decompressor");
    }
    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    const DatasetVersionRef managed{"enc", "US5EDGES", std::string(64, 'e')};
    std::optional<std::uint64_t> order;
    {
        FeatureStore writer(root / "queued.sqlite", FeatureStore::Mode::readWrite,
                            {.inventory = authority, .parallelEncoding = true});
        writer.bindInventory(authority);
        bool queued = false;
        require(writer.stage(managed, chartRecords(cell), {}, [&] { queued = true; }) ==
                FeatureStore::StageResult::written && queued, "stage compact cell through the queue");
        check(writer, managed, false);
        order = writer.managedRecordOrder(managed);
    }
    require(rows(root / "queued.sqlite") == std::array<sqlite3_int64, 4>{3, 5, 1, 11},
            "a queued cell did not reference edges, pack soundings and compress payloads");

    // Without room for its encoder, a streamed cell keeps plain rows.
    {
        auto tight = std::make_shared<ResourceManager>(
            ResourceBudgets{.cpuBytes = 64U << 20, .temporaryBytes = 1U << 20});
        FeatureStore store(root / "tight.sqlite", FeatureStore::Mode::readWrite, {.resources = tight});
        store.replace(plain.source, plain.member, plain.fingerprint, cell);
        check(store, plain, true);
        require(tight->snapshot().bytes[static_cast<std::size_t>(ResourceKind::preparation)] == 0,
                "a streamed cell kept its encoder reservation");
    }
    require(rows(root / "tight.sqlite") == std::array<sqlite3_int64, 4>{0, 0, 1, 11},
            "a streamed cell without room for its encoder compressed rows");

    // Matching the edges of a feature with more than 64 KiB of WKB reserves
    // its scratch until the row is written. Refused, the feature stays packed.
    {
        ChartDataset large;
        large.metadata.cell = "US5LARGE";
        large.features.push_back(cell.features[0]);
        auto points = a;
        const auto tail = run(a.back(), 917, -433, 4500);
        points.insert(points.end(), tail.begin() + 1, tail.end());
        const auto long_ = line(points);
        add("long", "DEPCNT", "DepthContour", long_);
        large.features.push_back(std::move(cell.features.back()));
        cell.features.pop_back();
        const auto wkb = static_cast<std::size_t>(large.features[1].geometry.size());
        require(wkb > (64U << 10), "the large compact feature is not large");
        const auto streaming = feature_payload::Compressor::maxHeapBytes() + feature_payload::sharedCompressionBytes() +
                               packed_geometry::EdgeIndex::maxHeapBytes() + 2 * (64U << 10);
        const auto stored = [](const fs::path& file) {
            auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READONLY);
            sqlite::Statement row(db.get(), "SELECT substr(geometry, 1, 1) = x'03', wkb_bytes > 0, "
                                            "substr(payload, 1, 1) >= x'80' FROM dataset_record WHERE ordinal = 1");
            require(row.row(), "read the large compact row");
            return std::array{row.integer(0), row.integer(1), row.integer(2)};
        };
        const DatasetVersionRef version{"enc", "US5LARGE", "1"};
        for (const bool room : {true, false}) {
            auto resources = std::make_shared<ResourceManager>(ResourceBudgets{
                .cpuBytes = 128U << 20, .temporaryBytes = room ? 64U << 20 : streaming + (64U << 10)});
            const auto preparation = static_cast<std::size_t>(ResourceKind::preparation);
            const auto file = root / (room ? "large.sqlite" : "large-tight.sqlite");
            {
                FeatureStore store(file, FeatureStore::Mode::readWrite, {.resources = resources});
                store.replace(version.source, version.member, version.fingerprint, large);
                requireSameDataset(large, store.dataset(version).value());
                const auto record = store.recordAtOrdinal(version, 1);
                require(record && same(*record, large.features[1]), "a large compact feature changed");
            }
            const auto snapshot = resources->snapshot();
            require(snapshot.bytes[preparation] == 0 &&
                    (snapshot.peakBytes[preparation] >= streaming + 2 * wkb) == room,
                    "matching a large feature was not charged and released");
            require(stored(file) == (room ? std::array<sqlite3_int64, 3>{1, 1, 1} : std::array<sqlite3_int64, 3>{0, 1, 1}),
                    "a large feature did not reference its edge, or did beyond its reservation");
        }
        auto resources = std::make_shared<ResourceManager>();
        const DatasetVersionRef queued{"enc", "US5LARGE", std::string(64, 'f')};
        const auto file = root / "large-queued.sqlite";
        {
            FeatureStore writer(file, FeatureStore::Mode::readWrite,
                                {.resources = resources, .inventory = authority, .parallelEncoding = true});
            writer.bindInventory(authority);
            bool staged = false;
            require(writer.stage(queued, chartRecords(large), {}, [&] { staged = true; }) ==
                    FeatureStore::StageResult::written && staged, "stage a large compact cell through the queue");
            requireSameDataset(large, writer.dataset(queued).value());
        }
        require(stored(file) == std::array<sqlite3_int64, 3>{1, 1, 1}, "a queued large feature did not reference its edge");
    }

    // A schema 10 store stays readable by earlier releases.
    const auto prior = root / "schema-10.sqlite";
    { FeatureStore fresh(prior); }
    {
        auto db = sqlite::open(prior.c_str(), SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(), "PRAGMA user_version=10");
    }
    {
        FeatureStore writer(prior, FeatureStore::Mode::readWrite, {.inventory = authority, .parallelEncoding = true});
        writer.bindInventory(authority);
        require(writer.stage(managed, chartRecords(cell)) == FeatureStore::StageResult::written,
                "stage schema 10 cell");
        check(writer, managed, false);
        require(writer.managedRecordOrder(managed) == order, "compact forms changed the record order");
    }
    require(rows(prior) == std::array<sqlite3_int64, 4>{0, 0, 0, 10}, "a schema 10 store gained compact rows");

    // An OSEA owner stored by edge reference is not a derivation owner, so its
    // boundary run keeps packed coordinates.
    {
        Points loop = a;
        loop.insert(loop.end(), b.begin() + 1, b.end());
        loop.insert(loop.end(), c.begin() + 1, c.end());
        ChartDataset tile;
        tile.metadata.cell = "EDGEOWNER";
        const auto closed = line(loop);
        auto& edge = tile.features.emplace_back(feature("Edge:loop", {}, &closed));
        edge.kind = RecordKind::spatial;
        edge.sourceType = "Edge";
        edge.type = "Edge";
        edge.attributes.clear();
        OGRPolygon land;
        OGRLinearRing shore;
        for (const auto& [x, y] : loop) shore.addPoint(e7(x), e7(y));
        land.addRing(&shore);
        auto& owner = tile.features.emplace_back(feature("land", "Edge Owner", &land));
        owner.sourceType = "osea:LandArea";
        owner.type = "LandArea";
        auto boundary = owner;
        boundary.sourceId += "/boundary";
        boundary.sourceType = "osea:boundary";
        boundary.type = "Coastline";
        const auto run = line(Points(loop.begin() + 5, loop.begin() + 60));
        const auto runRecord = feature("run", {}, &run);
        boundary.geometry = runRecord.geometry;
        boundary.bounds = runRecord.bounds;
        tile.features.push_back(boundary);
        const DatasetVersionRef version{"osea", "edge-owner", "1"};
        const auto file = root / "edge-owner.sqlite";
        {
            FeatureStore store(file);
            store.replace(version.source, version.member, version.fingerprint, tile);
            requireSameDataset(tile, store.dataset(version).value());
            std::size_t replayed = 0;
            store.records(version)->replay([&](const ChartFeature& record) {
                require(same(record, tile.features[replayed++]), "record replay changed an OSEA edge owner row");
            });
            require(replayed == tile.features.size(), "record replay missed an OSEA edge owner row");
            const auto stored = store.feature(version.source, version.member, boundary.sourceId);
            require(stored && stored->geometry == boundary.geometry, "an OSEA boundary changed beside an edge owner");
        }
        auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READONLY);
        sqlite::Statement row(db.get(), "SELECT count(*) FILTER (WHERE substr(geometry, 1, 1) = x'03'), "
                                        "count(*) FILTER (WHERE wkb_bytes < 0) FROM dataset_record");
        require(row.row() && row.integer(0) == 1 && row.integer(1) == 0,
                "a boundary was derived from an owner stored by edge reference");
    }

    // An edge reference names a spatial record. Another record is invalid.
    {
        auto db = sqlite::open((root / "stream.sqlite").c_str(), SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(), "UPDATE dataset_record SET record_kind = 0 WHERE ordinal = 1");
    }
    FeatureStore store(root / "stream.sqlite", FeatureStore::Mode::readOnly);
    bool rejected = false;
    try { (void)store.recordAtOrdinal(plain, 3); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "an edge reference to a record that is not spatial was accepted");
}

// A shard created to complete an interrupted layout takes the root's schema.
void testShardCompletion(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    fs::create_directories(root);
    const auto layout = root / "features.sqlite";
    const auto part = [&](int shard) {
        auto path = layout;
        path += ".part-" + std::to_string(shard) + ".sqlite";
        return path;
    };
    const auto version = [](const fs::path& file) {
        auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READONLY);
        sqlite::Statement row(db.get(), "PRAGMA user_version");
        require(row.row(), "read a shard schema");
        return row.integer(0);
    };
    { FeatureStore created(layout, FeatureStore::Mode::readWrite, {.shards = 2}); }
    {
        auto db = sqlite::open(layout.c_str(), SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(), "PRAGMA user_version=10");
    }
    for (const auto* suffix : {"", "-wal", "-shm"}) {
        auto file = part(1);
        file += suffix;
        fs::remove(file);
    }
    { FeatureStore completed(layout, FeatureStore::Mode::readWrite, {.shards = 2}); }
    require(fs::exists(part(1)) && version(part(1)) == 10 && version(part(0)) == 11 && version(layout) == 10,
            "a shard created to complete a schema 10 layout did not take the root's schema");
}

void testParallelEncoding(const std::filesystem::path& root) {
    using namespace chart;
    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    auto resources = std::make_shared<ResourceManager>();
    FeatureStore writer(root / "parallel.sqlite", FeatureStore::Mode::readWrite,
                        {.resources = resources, .inventory = authority, .parallelEncoding = true});
    writer.bindInventory(authority);
    FeatureStore serial(root / "serial.sqlite");
    serial.bindInventory(authority);
    const DatasetVersionRef a{"pack", "a", std::string(64, 'a')};
    const DatasetVersionRef b{"pack", "b", std::string(64, 'b')};
    const DatasetVersionRef c{"pack", "c", std::string(64, 'c')};
    const auto data = completeDataset();
    serial.stage(a, data);

    // A second producer must be able to complete while the first is in replay.
    std::promise<void> entered, release;
    auto gate = release.get_future();
    const ChartRecordSource slow{data.metadata, [&](const ChartRecordConsumer& consume) {
        entered.set_value();
        gate.wait();
        for (const auto& record : data.features) consume(record);
    }};
    auto first = std::async(std::launch::async, [&] { return writer.stage(a, slow); });
    struct ReleaseGate {
        std::promise<void>* signal;
        ~ReleaseGate() { if (signal) signal->set_value(); }
    } guard{&release};
    const auto enteredStatus = entered.get_future().wait_for(std::chrono::seconds(5));
    auto second = std::async(std::launch::async, [&] { return writer.stage(b, chartRecords(data)); });
    const auto status = second.wait_for(std::chrono::seconds(5));
    release.set_value();
    guard.signal = nullptr;
    require(first.get() == FeatureStore::StageResult::written && second.get() == FeatureStore::StageResult::written &&
            enteredStatus == std::future_status::ready && status == std::future_status::ready,
            "Parallel feature encoding blocked behind another producer");
    require(writer.managedRecordOrder(a) == serial.managedRecordOrder(a) &&
            writer.managedRecordOrder(b) == serial.managedRecordOrder(a), "Queued write changed record order");
    require(writer.stage(b, chartRecords(data)) == FeatureStore::StageResult::retained,
            "Queued duplicate replaced the winning generation");
    std::stop_source stop;
    const ChartRecordSource interrupted{data.metadata, [&](const ChartRecordConsumer& consume) {
        consume(data.features.front());
        stop.request_stop();
    }};
    bool canceled = false;
    try { writer.stage(c, interrupted, stop.get_token()); }
    catch (const std::runtime_error&) { canceled = true; }
    require(canceled && !writer.containsManaged(c), "Queued cancellation left a partial cell");

    auto large = chartRecords(data);
    large.metadata.sourceAttributes.emplace_back("literal", std::string(3U << 20, 'x'));
    bool queued = false;
    const DatasetVersionRef d{"pack", "d", std::string(64, 'd')};
    writer.stage(d, large, {}, [&] { queued = true; });
    require(!queued && writer.containsManaged(d), "Large metadata exceeded the queue allowance");

    // Force the queue allowance to overflow with a replayable source.
    const ChartRecordSource dense{data.metadata, [&](const ChartRecordConsumer& consume) {
        for (int i = 0; i < 6000; ++i) consume(data.features.front());
    }};
    bool overlapped = false;
    writer.stage(c, dense, {}, [&] { overlapped = true; });
    require(!overlapped, "Spilled input retained a borrowed cursor during portrayal");
    serial.stage(c, dense);
    require(writer.managedRecordOrder(c) == serial.managedRecordOrder(c) &&
            writer.metadata(c)->recordCount == 6000 && resources->snapshot().temporaryBytes == 0,
            "Streaming fallback lost records or retained queue memory");
}

void testInitialImport(const std::filesystem::path& root, bool parallel = false, unsigned shards = 1) {
    using namespace chart;
    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    const auto file = root / "features.sqlite";
    const DatasetVersionRef a{"pack", "a.osea", std::string(64, 'a')};
    const DatasetVersionRef b{"pack", "b.osea", std::string(64, 'b')};
    ChartDataset cell;
    cell.metadata.cell = "TEST";
    OGRLineString line;
    for (int i = 0; i < 100; ++i) line.addPoint((10000000 + i) / 1e7, 2.);
    cell.features.push_back(feature("1", "Harbour", &line));
    cell.features.back().sourceType = "osea:AnchorageArea";
    {
        const FeatureRegion regions[]{{"a", 30., 40., 1}, {"b", 15., 45., 1}};
        FeatureStore writer(file, FeatureStore::Mode::readWrite,
                            {.parallelEncoding = parallel, .shards = shards, .regions = regions});
        writer.bindInventory(authority);
        require(writer.beginInitialImport(), "Fresh writer rejected initial import");
        std::stop_source stop;
        bool cancelled = false;
        try {
            writer.stageGroup([&](const auto& stage) {
                stage(a, chartRecords(cell), {}, {});
                stop.request_stop();
            }, stop.get_token());
        } catch (const std::runtime_error&) { cancelled = true; }
        require(cancelled && !writer.containsManaged(a), "Interrupted group exposed staged rows");
        bool rolledBack = false;
        try {
            writer.stageGroup([&](const auto& stage) {
                stage(a, chartRecords(cell), {}, {});
                stage(a, chartRecords(cell), {}, {});
            });
        } catch (const std::runtime_error&) { rolledBack = true; }
        require(rolledBack && !writer.containsManaged(a), "Duplicate key left a partial initial index");
        bool queued = false;
        if (parallel) {
            bool rejected = false;
            try {
                writer.stageGroup([&](const auto& stage) {
                    stage(a, chartRecords(cell), {}, [] { throw std::runtime_error("portrayal failure"); });
                });
            } catch (const std::runtime_error&) { rejected = true; }
            require(rejected && !writer.containsManaged(a), "A failed overlapping portrayal escaped rollback");
        }
        writer.stageGroup([&](const auto& stage) {
            stage(a, chartRecords(cell), {}, [&] { queued = true; });
            stage(b, chartRecords(cell), {}, {});
        });
        require(queued == parallel, "Independent work must run only when staging is asynchronous");
        writer.endInitialImport();
        require(!writer.beginInitialImport(), "Existing index entered initial import");
    }
    FeatureStore read(file, FeatureStore::Mode::readOnly);
    for (const auto& version : {a, b}) {
        const auto restored = read.recordAtOrdinal(version, 0);
        require(restored && restored->geometry == cell.features.front().geometry && read.search({}).empty(),
                "Staged coordinates changed or became visible before activation");
    }
    if (shards > 1) return;
    auto db = sqlite::open(file.c_str(), SQLITE_OPEN_READONLY);
    const sqlite::Statement compact(db.get(), "SELECT count(*) FROM dataset_record WHERE length(geometry)<wkb_bytes");
    const sqlite::Statement mode(db.get(), "PRAGMA journal_mode");
    require(compact.row() && compact.integer(0) == 2 && mode.row() && mode.text(0) == "wal",
            "Grouped import missed packed geometry or left the index outside WAL mode");
}

void testStreamedGeneration(const std::filesystem::path& root) {
    using namespace chart;
    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    FeatureStore writer(root / "features.sqlite");
    writer.bindInventory(authority);
    const DatasetVersionRef first{"/test/streamed.zip", "TEST.000", std::string(64, 'a')};
    const DatasetVersionRef second{first.source, first.member, std::string(64, 'b')};
    auto expected = completeDataset();
    auto last = feature("4", "Second Anchorage", nullptr);
    last.links.push_back({RecordKind::information, "informationType", "1", "AdditionalInformation", "providesInformation"});
    expected.features.push_back(std::move(last));

    std::size_t yielded = 0;
    const ChartRecordSource source{expected.metadata, [&](const ChartRecordConsumer& consume) {
        for (const auto& record : expected.features) {
            consume(record);
            ++yielded;
        }
    }};
    require(writer.stage(first, source) == FeatureStore::StageResult::written,
            "a new streamed generation did not report its records as authoritative");
    const auto staged = writer.metadata(first);
    require(yielded == expected.features.size() && writer.containsManaged(first) &&
            staged && staged->recordCount == expected.features.size() && writer.search({}).empty(),
            "streaming changed the count or publication status of staged records");
    {
        FeatureStore competing(root / "features.sqlite");
        competing.bindInventory(authority);
        require(competing.stage(first, source) == FeatureStore::StageResult::retained &&
                yielded == expected.features.size(),
                "staging an existing generation did not retain the authoritative record order");
    }

    const auto replay = writer.records(first);
    require(replay.has_value(), "a complete generation was unavailable for ordered replay");
    for (int pass = 0; pass < 2; ++pass) {
        ChartDataset restored{replay->metadata, {}};
        replay->replay([&](const ChartFeature& record) { restored.features.push_back(record); });
        requireSameDataset(expected, restored);
    }
    require(static_cast<bool>(replay->filteredReplay), "stored record replay lacks its kind filter");
    for (const auto kind : {RecordKind::feature, RecordKind::information, RecordKind::spatial}) {
        ChartDataset matching{expected.metadata, {}}, restored{replay->metadata, {}};
        std::vector<std::size_t> expectedOrdinals, ordinals;
        for (std::size_t index = 0; index < expected.features.size(); ++index) {
            if (expected.features[index].kind != kind) continue;
            matching.features.push_back(expected.features[index]);
            expectedOrdinals.push_back(index + 1);
        }
        replay->replayKind(kind, [&](const ChartFeature& record, std::size_t ordinal) {
            restored.features.push_back(record);
            ordinals.push_back(ordinal);
        });
        require(ordinals == expectedOrdinals, "filtered replay changed the original record ordinals");
        requireSameDataset(matching, restored);
    }

    for (const auto* records : {&source, &*replay}) {
        // Skip the first feature and its three links. The next one must
        // retain both its original pick ID and its own association.
        unsigned visited = 0;
        ChartDataset selected{records->metadata, {}};
        records->replayKind(RecordKind::feature, [&](const ChartFeature& record, std::size_t ordinal) {
            require(ordinal == 4, "Class filter renumbered a feature");
            selected.features.push_back(record);
        }, [&](std::string_view raw, std::string_view type) {
            return raw == "ACHARE" && type == "AnchorageArea" && ++visited == 2;
        });
        requireSameDataset(ChartDataset{expected.metadata, {expected.features.back()}}, selected);
    }

    const std::array<std::string_view, 3> sourceTypes{
        expected.features.front().sourceType, "Point3D", "unmapped-source-class"};
    ChartDataset matching{expected.metadata, {}}, selected{replay->metadata, {}};
    std::vector<std::size_t> expectedOrdinals, selectedOrdinals;
    for (std::size_t index = 0; index < expected.features.size(); ++index) {
        if (std::ranges::find(sourceTypes, std::string_view(expected.features[index].sourceType)) == sourceTypes.end()) continue;
        matching.features.push_back(expected.features[index]);
        expectedOrdinals.push_back(index + 1);
    }
    require(static_cast<bool>(replay->sourceTypeReplay), "stored record replay lacks its source class filter");
    replay->replaySourceTypes(sourceTypes, ChartRecordLinks::required, [&](const ChartFeature& record, std::size_t ordinal) {
        selected.features.push_back(record);
        selectedOrdinals.push_back(ordinal);
    });
    require(selectedOrdinals == expectedOrdinals, "source class replay changed the original record ordinals");
    requireSameDataset(matching, selected);
    ChartDataset geometryOnly{replay->metadata, {}};
    replay->replaySourceTypes(sourceTypes, ChartRecordLinks::optional, [&](const ChartFeature& record, std::size_t ordinal) {
        require(ordinal == expectedOrdinals.at(geometryOnly.features.size()) && record.links.empty(),
                "geometry replay loaded unused associations or changed the ordinal");
        geometryOnly.features.push_back(record);
    });
    auto withoutLinks = matching;
    for (auto& record : withoutLinks.features) record.links.clear();
    requireSameDataset(withoutLinks, geometryOnly);
    ChartDataset fallback{expected.metadata, {}};
    const auto direct = chartRecords(expected);
    direct.replaySourceTypes(sourceTypes, ChartRecordLinks::required, [&](const ChartFeature& record, std::size_t ordinal) {
        require(ordinal == expectedOrdinals.at(fallback.features.size()), "in-memory replay changed the ordinal");
        fallback.features.push_back(record);
    });
    requireSameDataset(matching, fallback);
    const auto cancelsOnFirst = [&](const ChartRecordSource& records) {
        std::stop_source stop;
        std::size_t delivered{};
        try {
            records.replaySourceTypes(sourceTypes, ChartRecordLinks::required,
                [&](const ChartFeature&, std::size_t) {
                    ++delivered;
                    stop.request_stop();
                }, stop.get_token());
        } catch (const std::runtime_error&) {
            return delivered == 1;
        }
        return false;
    };
    require(cancelsOnFirst(*replay), "stored source class replay ignored the invocation stop token");
    const ChartDataset singleRecord{expected.metadata, {expected.features.front()}};
    require(cancelsOnFirst(chartRecords(singleRecord)), "source class replay ignored a stop in the last callback");

    std::stop_source readStop;
    const auto interrupted = writer.records(first, readStop.get_token());
    require(interrupted.has_value(), "could not open a cancelable filtered replay");
    std::size_t delivered = 0;
    bool canceledRead = false;
    try {
        interrupted->replayKind(RecordKind::feature, [&](const ChartFeature&, std::size_t) {
            ++delivered;
            readStop.request_stop();
        });
    } catch (const std::runtime_error&) {
        canceledRead = true;
    }
    require(canceledRead && delivered == 1, "an interrupted filtered replay kept delivering records");

    std::stop_source stop;
    const ChartRecordSource canceled{expected.metadata, [&](const ChartRecordConsumer& consume) {
        consume(expected.features.front());
        stop.request_stop();
    }};
    bool canceledWrite = false;
    try {
        writer.stage(second, canceled, stop.get_token());
    } catch (const std::runtime_error&) {
        canceledWrite = true;
    }
    require(canceledWrite && !writer.metadata(second) && !writer.records(second) && writer.containsManaged(first),
            "an interrupted record stream left a partial generation");

    // Replaying from the same store uses a read connection independent of
    // the staged write and must not deadlock or see the destination records.
    writer.stage(second, *replay);
    const auto restored = writer.dataset(second);
    require(restored.has_value(), "restaging a streamed generation failed");
    requireSameDataset(expected, *restored);
}

void testManagedAdoption(const std::filesystem::path& root) {
    using namespace chart;
    const auto authority = root / "chart-inventory.sqlite";
    const auto index = root / "features.sqlite";
    InventoryStore inventory(authority);
    FeatureStore writer(index);
    const DatasetVersionRef legacy{"/fixture.000", "", std::string(64, 'a')};
    const DatasetVersionRef unrelated{"/another.000", "", legacy.fingerprint};
    ChartDataset cell;
    cell.metadata.cell = "FIXTURE";
    const OGRPoint position(0, 0);
    cell.features.push_back(feature("mark", "Legacy seamark", &position));
    writer.replace(legacy.source, legacy.member, legacy.fingerprint, cell);
    writer.replace(unrelated.source, unrelated.member, unrelated.fingerprint, cell);
    const FeatureStore reader(index, FeatureStore::Mode::readOnly);
    writer.bindInventory(authority);
    require(!writer.containsManaged(legacy), "a standalone version was already enrolled in collection");
    require(writer.stage(legacy, chartRecords(cell)) == FeatureStore::StageResult::retained &&
            writer.containsManaged(legacy) && reader.metadata(legacy.source, legacy.member).has_value(),
            "adoption did not retain visible legacy rows");
    require(!writer.collectRetired(legacy.fingerprint) && reader.metadata(legacy).has_value(),
            "abandoned preparation collected a visible legacy fallback or allowed its ledger to be removed");
    const DatasetVersionRef successor{legacy.source, legacy.member, std::string(64, 'b')};
    writer.stage(successor, cell);
    InventoryRevision revision;
    revision.identity = cell.metadata.cell;
    revision.cell.cell = cell.metadata.cell;
    revision.cell.source = successor.source;
    revision.cell.member = successor.member;
    revision.cell.fingerprint = successor.fingerprint;
    revision.status = InventoryStatus::prepared;
    revision.generationManifest = "dataset-generations/successor.manifest";
    require(inventory.activateGeneration(revision, 0), "successor generation could not be activated");
    require(writer.collectRetired(legacy.fingerprint) && !reader.metadata(legacy).has_value() &&
            reader.metadata(unrelated).has_value(),
            "collection missed the adopted row or deleted an unrelated legacy row");
}

void writeArchiveCell(const std::filesystem::path& path, double longitude, const char* update = "S57_UPDN=0", int nodes = 1,
                      int coverageParts = 0) {
    auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
    require(driver, "S-57 fixture driver is unavailable");
    const char* const options[]{"S57_CSCL=14000", update, nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create(path.c_str(), 0, 0, 0, GDT_Unknown, options), GDALClose);
    require(dataset != nullptr, "could not create archive ENC fixture");
    const auto write = [&](const char* layerName, std::initializer_list<std::pair<const char*, int>> fields,
                           const OGRPoint* geometry = nullptr) {
        auto* layer = dataset->GetLayerByName(layerName);
        require(layer, "missing archive ENC fixture layer");
        const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> record(
            OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
        for (const auto& [field, value] : fields) record->SetField(field, value);
        if (geometry) require(record->SetGeometry(geometry) == OGRERR_NONE, "could not set ENC point geometry");
        else {
            const auto list = [&](const char* name, int value) { record->SetField(name, 1, &value); };
            list("NAME_RCNM", 110);
            list("NAME_RCID", 1);
            list("ORNT", 255);
            list("USAG", 255);
            list("MASK", 255);
        }
        require(layer->CreateFeature(record.get()) == OGRERR_NONE, "could not write archive ENC fixture record");
    };
    const OGRPoint position(longitude, 40.5);
    for (int id = 1; id <= nodes; ++id) {
        write("IsolatedNode", {{"RCNM", 110}, {"RCID", id}, {"RVER", 1}, {"RUIN", 1}}, &position);
    }
    // Separate squares, each bounded by one closed edge.
    const auto add = [&](const char* layerName, std::initializer_list<std::pair<const char*, int>> fields,
                         const OGRGeometry* geometry, int edge = 0) {
        auto* layer = dataset->GetLayerByName(layerName);
        require(layer, "missing coverage fixture layer");
        const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> record(
            OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
        for (const auto& [field, value] : fields) record->SetField(field, value);
        for (const auto& [field, value] : std::initializer_list<std::pair<const char*, int>>{
                 {"NAME_RCNM", 130}, {"NAME_RCID", edge}, {"ORNT", 1}, {"USAG", 1}, {"MASK", 2}}) {
            if (edge) record->SetField(field, 1, &value);
        }
        require(!geometry || record->SetGeometry(geometry) == OGRERR_NONE, "could not set coverage fixture geometry");
        require(layer->CreateFeature(record.get()) == OGRERR_NONE, "could not write coverage fixture record");
    };
    const auto corner = [&](int part) { return OGRPoint(longitude + 0.01 * part, 40.5); };
    for (int part = 1; part <= coverageParts; ++part) {
        const auto start = corner(part);
        add("ConnectedNode", {{"RCNM", 120}, {"RCID", part}, {"RVER", 1}, {"RUIN", 1}}, &start);
    }
    for (int part = 1; part <= coverageParts; ++part) {
        const auto start = corner(part);
        OGRLineString square;
        for (const auto& [x, y] : std::initializer_list<std::pair<double, double>>{
                 {0, 0}, {0.005, 0}, {0.005, 0.005}, {0, 0.005}, {0, 0}})
            square.addPoint(start.getX() + x, start.getY() + y);
        add("Edge", {{"RCNM", 130}, {"RCID", part}, {"RVER", 1}, {"RUIN", 1},
                     {"NAME_RCNM_0", 120}, {"NAME_RCID_0", part}, {"ORNT_0", 255}, {"USAG_0", 255},
                     {"TOPI_0", 1}, {"MASK_0", 255}, {"NAME_RCNM_1", 120}, {"NAME_RCID_1", part},
                     {"ORNT_1", 255}, {"USAG_1", 255}, {"TOPI_1", 2}, {"MASK_1", 255}}, &square);
    }
    write("BOYLAT", {{"RCID", 1}, {"PRIM", 1}, {"GRUP", 2}, {"OBJL", 17}, {"RVER", 1}, {"FIDN", 1},
                     {"FIDS", 1}, {"AGEN", 540}, {"BOYSHP", 1}, {"CATLAM", 1}});
    for (int part = 1; part <= coverageParts; ++part) {
        add("M_COVR", {{"RCID", 1 + part}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 302}, {"RVER", 1}, {"FIDN", 1 + part},
                       {"FIDS", 1}, {"AGEN", 540}, {"CATCOV", 1}}, nullptr, part);
    }
}

void testRecordOverflow(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    registerGdalDrivers();
    fs::create_directories(root / "spill");
    const auto file = root / "US5SPOOL.000";
    writeArchiveCell(file, -72, "S57_UPDN=0", 2048);
    const auto expected = readChartDataset(file);
    const auto records = spoolChartDataset(file, root / "spill");
    require(!fs::is_empty(root / "spill"), "Fixture did not overflow the record buffer");
    ChartDataset actual{records.metadata, {}};
    records.replay([&](const auto& row) { actual.features.push_back(row); });
    requireSameDataset(expected, actual);
    std::size_t nodes{};
    records.replayKind(RecordKind::spatial, [&](const auto& row, std::size_t ordinal) {
        ++nodes;
        require(expected.features.at(ordinal - 1).sourceId == row.sourceId, "Record ordinal changed at spill");
    });
    require(nodes == 2048, "Filtered spill replay lost S-57 nodes");
    const auto spill = fs::directory_iterator(root / "spill")->path();
    const auto bytes = fs::file_size(spill);
    require(bytes > 8, "Missing normalized spill block");
    fs::resize_file(spill, bytes - 1);
    bool rejected = false;
    try {
        records.replay([](const auto&) {});
    } catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "Truncated record spill was accepted");
}

void writeNoaaArchive(const std::filesystem::path& root, const std::string& id, int coverageParts = 0) {
    const auto base = root / (id + ".000");
    writeArchiveCell(base, -72, "S57_UPDN=0", 1, coverageParts);
    std::ifstream input(base, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(input), {});
    const auto path = root / "noaa" / (id + ".zip");
    std::unique_ptr<void, decltype(&CPLCloseZip)> zip(CPLCreateZip(path.c_str(), nullptr), CPLCloseZip);
    require(zip && !bytes.empty() && CPLCreateFileInZip(zip.get(), base.filename().c_str(), nullptr) == CE_None &&
            CPLWriteFileInZip(zip.get(), bytes.data(), static_cast<int>(bytes.size())) == CE_None &&
            CPLCloseFileInZip(zip.get()) == CE_None && CPLCloseZip(zip.release()) == CE_None, "Create NOAA fixture");
}

void testNoaaInitialImport(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    registerGdalDrivers();
    ChartSources sources;
    sources.offline = true;
    sources.profilePreparation = true;
    sources.featureWriters = 1;
    prep::Session session(true);
    sources.cacheDirectory = root;
    sources.meshRequest.verifyFrames = true;
    sources.resources = std::make_shared<ResourceManager>();
    fs::create_directories(root / "noaa");
    std::vector<std::string> cells;
    // Omit one archive from the second group. The first group must publish
    // before reporting success and the remaining good cells must recover.
    for (int i = 0; i < 128; ++i) {
        const auto& id = cells.emplace_back("US5A" + std::to_string(1000 + i));
        if (i == 96) continue;
        writeNoaaArchive(root, id);
    }
    InventoryStore inventory(root / "chart-inventory.sqlite");
    WorkerPool pool(2, sources.resources, WorkerPool::CountPolicy::headless);
    ChartLoader loader(pool, ChartLoader::Purpose::preparation);
    std::vector<std::string> completed;
    loader.warmCached(sources, {}, cells, [&](const auto& id, auto error) {
        if (completed.empty()) {
            // Private bundles use one writeback and three rename barriers.
            // Portable staging uses six directories per cell and two shared.
            if (prep::groupSync.calls) {
                require(prep::groupSync.calls == 1 && prep::fileSync.calls == 0 && prep::directorySync.calls == 3,
                        "Repeated or missing group writeback");
            } else {
                require(prep::directorySync.calls == 6 * 64 + 2, "Repeated or missing generation barriers");
            }
            require(prep::peak == 1 && prep::active == 0, "Writer limit or handoff violated");
            require(prep::activate.calls == 1, "Expected a single inventory activation");
            if constexpr (nativeFeatureShards > 1)
                require(prep::writerWait.calls == 64, "An import bypassed the shared writer gate");
            for (const auto& entry : std::span(cells).first(64)) {
                require(inventory.active("installed", entry, false).has_value(), "Incomplete first group at handoff");
            }
        }
        require(static_cast<bool>(error) == (id == cells[96]), "Unexpected NOAA preparation result");
        const auto head = inventory.active("installed", id, false);
        if (error) require(!head, "Published a missing NOAA cell");
        else require(head && fs::is_regular_file(root / head->generationManifest), "Missing NOAA publication");
        completed.push_back(id);
    }, {}, Priority::visibleChart);
    require(!fs::is_empty(root / "source-locks") &&
            std::ranges::distance(fs::directory_iterator(root / "source-locks")) <= 256,
            "Unbounded source staging locks");
    for (const auto& entry : fs::directory_iterator(root / generationDirectory))
        if (entry.is_directory()) require(!fs::exists(entry.path() / ".source.lock"), "Per-generation source lock");
    std::ranges::sort(completed);
    require(completed == cells, "Missing or repeated completion after NOAA group rollback");
    const auto file = root / "features.sqlite";
    const auto datasets = [](const fs::path& file) {
        auto db = sqlite::open(file.string().c_str(), SQLITE_OPEN_READONLY);
        sqlite::Statement check(db.get(), "SELECT journal_mode,(SELECT count(*) FROM dataset) FROM pragma_journal_mode");
        require(check.row() && check.text(0) == "wal", "NOAA index did not return to WAL after rollback");
        return check.integer(1);
    };
    auto count = datasets(file);
    if constexpr (nativeFeatureShards > 1) {
        require(count == 0, "NOAA datasets leaked into the routing directory");
        for (unsigned i = 0; i < nativeFeatureShards; ++i)
            count += datasets(file.string() + ".part-" + std::to_string(i) + ".sqlite");
    }
    require(count == 127, "Failed to restore the NOAA feature store");
    const FeatureStore reopened(file, FeatureStore::Mode::readOnly);
    for (const auto& id : cells) {
        const auto head = inventory.active("installed", id, false);
        if (head) require(reopened.containsManaged(
            {datasetSourceRecord(root, portablePathText(head->cell.source)), {}, head->cell.fingerprint}),
                          "Published NOAA generation not reachable after reopening shards");
    }
}

// An existing index groups only new cells with a cached archive. A failed group
// retries individually without stopping the groups after it.
void testNoaaBatchedImport(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    registerGdalDrivers();
    ChartSources sources;
    sources.offline = true;
    sources.profilePreparation = true;
    sources.cacheDirectory = root;
    sources.meshRequest.verifyFrames = true;
    sources.resources = std::make_shared<ResourceManager>();
    fs::create_directories(root / "noaa");
    // Cell 0 is installed first, 5 has no archive and 70 a corrupt one.
    std::vector<std::string> cells;
    for (int i = 0; i < 194; ++i) {
        const auto& id = cells.emplace_back("US5B" + std::to_string(1000 + i));
        if (i == 5) continue;
        if (i == 70) {
            std::ofstream(root / "noaa" / (id + ".zip"), std::ios::binary) << "not a zip archive";
            continue;
        }
        writeNoaaArchive(root, id);
    }
    InventoryStore inventory(root / "chart-inventory.sqlite");
    WorkerPool pool(2, sources.resources, WorkerPool::CountPolicy::headless);
    {
        ChartLoader loader(pool, ChartLoader::Purpose::preparation);
        loader.warmCached(sources, {}, std::span(cells).first(1), [&](const auto&, auto error) {
            require(!error, "Initial NOAA cell failed");
        }, {}, Priority::visibleChart);
    }
    require(fs::exists(root / "features.sqlite") && inventory.active("installed", cells[0], false),
            "Missing existing feature index");
    const auto failed = [&](const std::string& id) { return id == cells[5] || id == cells[70]; };
    std::vector<std::string> completed;
    bool grouped = false;
    {
        prep::Session session(true);
        ChartLoader loader(pool, ChartLoader::Purpose::preparation);
        loader.warmCached(sources, {}, cells, [&](const auto& id, auto error) {
            if (completed.empty() && prep::groupSync.calls) {
                // The first group shares one writeback and activation. Its
                // feature commits wait for that writeback instead of a WAL sync.
                grouped = true;
                require(prep::groupSync.calls == 1 && prep::fileSync.calls == 0 && prep::activate.calls == 1,
                        "Repeated or missing group writeback with an existing index");
                for (const auto& entry : std::span(cells).subspan(1, 4))
                    require(inventory.active("installed", entry, false).has_value(), "Incomplete group at handoff");
            }
            require(static_cast<bool>(error) == failed(id), "Unexpected batched NOAA result for " + id);
            const auto head = inventory.active("installed", id, false);
            require(static_cast<bool>(head) != failed(id), "Wrong NOAA publication for " + id);
            completed.push_back(id);
        }, {}, Priority::visibleChart);
        // The corrupt archive fails the second of three groups. Its other
        // cells activate individually.
        if (grouped) {
            require(prep::groupSync.calls == 2 && prep::activate.calls == 2 + 63, "Groups stopped after one failure");
            require(prep::fileSync.calls > 0, "Restoring did not sync the feature WAL");
        }
    }
    std::ranges::sort(completed);
    require(completed == cells, "Missing or repeated completion in batched NOAA import");
    const FeatureStore reopened(root / "features.sqlite", FeatureStore::Mode::readOnly);
    for (const auto& id : cells) {
        const auto head = inventory.active("installed", id, false);
        if (head) require(reopened.containsManaged(
            {datasetSourceRecord(root, portablePathText(head->cell.source)), {}, head->cell.fingerprint}),
                          "Batched NOAA generation not reachable after reopening");
    }
}

// The viewer publishes cells it prepares in the background a few at a time.
// Results must match cells prepared one by one, and a cell that is installed,
// corrupt, in use or rejected must not affect the others.
void testBackgroundPublication(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    registerGdalDrivers();
    constexpr std::size_t installed = 2, corrupt = 4, busy = 6, rejected = 9;
    std::vector<std::string> cells;
    for (int i = 0; i < 14; ++i) cells.push_back("US5C" + std::to_string(1000 + i));
    // The archives record their time of creation, so every cache needs copies.
    fs::create_directories(root / "noaa");
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (i != corrupt) writeNoaaArchive(root, cells[i]);
        else std::ofstream(root / "noaa" / (cells[i] + ".zip"), std::ios::binary) << "not a zip archive";
    }
    const auto sourcesFor = [&](const fs::path& cache) {
        fs::create_directories(cache);
        fs::copy(root / "noaa", cache / "noaa");
        ChartSources sources;
        sources.offline = true;
        sources.cacheDirectory = cache;
        sources.resources = std::make_shared<ResourceManager>();
        return sources;
    };
    const auto rows = [&](const fs::path& cache, const InventoryRevision& head) {
        const FeatureStore reader(cache / "features.sqlite", FeatureStore::Mode::readOnly);
        const DatasetVersionRef version{datasetSourceRecord(cache, portablePathText(head.cell.source)), {},
                                        head.cell.fingerprint};
        require(reader.containsManaged(version), "Published a chart without its feature rows");
        return reader.dataset(version).value();
    };
    const auto mesh = [&](const fs::path& cache, const InventoryRevision& head) {
        auto path = cache / head.generationManifest;
        path.replace_extension(".mesh");
        std::ifstream input(path, std::ios::binary);
        const std::string bytes(std::istreambuf_iterator<char>(input), {});
        require(!bytes.empty(), "Published a chart without its mesh");
        return bytes;
    };
    const auto directories = [](const fs::path& cache) {
        std::set<std::string> names;
        for (const auto& entry : fs::directory_iterator(cache))
            if (entry.is_directory()) names.insert(entry.path().filename().string());
        return names;
    };

    const auto separate = sourcesFor(root / "separate");
    {
        WorkerPool pool(2, separate.resources, WorkerPool::CountPolicy::headless);
        ChartLoader loader(pool);
        for (std::size_t i = 0; i < cells.size(); ++i) {
            loader.warmCached(separate, {}, std::span(cells).subspan(i, 1), [&](const auto&, auto error) {
                require(static_cast<bool>(error) == (i == corrupt), "Unexpected result of a separate cell");
            }, {});
        }
    }
    const InventoryStore expected(separate.cacheDirectory / "chart-inventory.sqlite");

    auto sources = sourcesFor(root / "grouped");
    sources.profilePreparation = true;
    InventoryStore inventory(sources.cacheDirectory / "chart-inventory.sqlite");
    WorkerPool pool(3, sources.resources, WorkerPool::CountPolicy::headless);
    {
        ChartLoader loader(pool);
        loader.warmCached(sources, {}, std::span(cells).subspan(installed, 1), [&](const auto&, auto error) {
            require(!error, "Could not install the first cell");
        }, {});
    }
    {
        auto db = sqlite::open((sources.cacheDirectory / "chart-inventory.sqlite").string().c_str(), SQLITE_OPEN_READWRITE);
        const auto trigger = "CREATE TRIGGER reject_head BEFORE INSERT ON head WHEN new.identity='" + cells[rejected] +
            "' BEGIN SELECT RAISE(ABORT,'test publication failure'); END";
        sqlite::check(db.get(), sqlite3_exec(db.get(), trigger.c_str(), nullptr, nullptr, nullptr), "Reject one head");
    }
    std::vector<std::string> completed;
    {
        std::optional<CacheLock> held(std::in_place, sources.cacheDirectory / "noaa" / (cells[busy] + ".zip.lock"),
                                      std::stop_token{});
        prep::Session session(true);
        ChartLoader loader(pool);
        loader.warmCached(sources, {}, cells, [&](const auto& id, auto error) {
            require(static_cast<bool>(error) == (id == cells[corrupt] || id == cells[rejected]),
                    "Unexpected result in a published group for " + id);
            require(static_cast<bool>(inventory.active("installed", id, false)) == !error,
                    "Reported a cell before its publication: " + id);
            completed.push_back(id);
            // Waiting for this cell with others unpublished would never end.
            if (completed.size() + 1 == cells.size()) {
                require(held && std::ranges::find(completed, cells[busy]) == completed.end(), "Prepared a cell in use");
                held.reset();
            }
        }, {}, Priority::nearbyChart, 2);
#ifdef __linux__
        // The rejected cell undoes one group, whose cells then publish alone.
        require(prep::activate.calls < cells.size(), "Background cells were not published in groups");
#endif
    }
    std::ranges::sort(completed);
    require(completed == cells, "Missing or repeated completion of background cells");
    require(directories(sources.cacheDirectory) == directories(separate.cacheDirectory),
            "Background publication left its staging directory");
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (i == corrupt || i == rejected) continue;
        const auto one = expected.active("installed", cells[i], false), other = inventory.active("installed", cells[i], false);
        require(one && other && one->cell.fingerprint == other->cell.fingerprint, "Different published revision");
        require(mesh(separate.cacheDirectory, *one) == mesh(sources.cacheDirectory, *other), "Different background mesh");
        requireSameDataset(rows(separate.cacheDirectory, *one), rows(sources.cacheDirectory, *other));
    }

    // A new viewport cancels the batch without waiting for the disk. Finished
    // cells are still published, and the rest can be prepared later. A slow
    // disk can report the first cell after all others are prepared, so one
    // cell stays in use until the cancellation.
    const auto moved = sourcesFor(root / "moved");
    const InventoryStore after(moved.cacheDirectory / "chart-inventory.sqlite");
    std::set<std::string> kept;
    {
        std::optional<CacheLock> held(std::in_place, moved.cacheDirectory / "noaa" / (cells[busy] + ".zip.lock"),
                                      std::stop_token{});
        ChartLoader loader(pool);
        std::stop_source stop;
        loader.warmCached(moved, {}, cells, [&](const auto& id, auto error) {
            if (!error) kept.insert(id);
            if (kept.empty()) return;
            stop.request_stop();
            held.reset();
        }, stop.get_token());
    }
    std::size_t published = 0;
    for (const auto& id : cells) {
        const bool active = after.active("installed", id, false).has_value();
        require(active || !kept.contains(id), "A cancelled batch reported a cell that it did not publish");
        published += active;
    }
    require(!kept.empty() && published + 1 < cells.size(), "A cancelled batch did not stop");
    require(directories(moved.cacheDirectory) == directories(separate.cacheDirectory),
            "A cancelled batch left its staging directory");
    ChartLoader loader(pool);
    std::size_t remaining = 0;
    loader.warmCached(moved, {}, cells, [&](const auto& id, auto error) {
        require(static_cast<bool>(error) == (id == cells[corrupt]), "Could not resume a cancelled batch");
        ++remaining;
    }, {});
    require(remaining == cells.size(), "Resuming omitted a completion");
}

#ifdef __linux__
// The view moves on while a group waits for the inventory. Its cells still
// become active, although their coverage no longer fits in memory. Cells that
// were cancelled in the middle of their preparation are free for the next view.
void testOvertakenPublication(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    registerGdalDrivers();
    ChartSources sources;
    sources.offline = true;
    sources.cacheDirectory = root;
    sources.resources = std::make_shared<ResourceManager>();
    fs::create_directories(root / "noaa");
    std::vector<std::string> cells;
    for (int i = 0; i < 16; ++i) writeNoaaArchive(root, cells.emplace_back("US5D" + std::to_string(1000 + i)), 20);
    const InventoryStore inventory(root / "chart-inventory.sqlite");
    const auto bundles = [&] {
        std::error_code missing;
        std::size_t count = 0;
        for (const auto& entry : fs::directory_iterator(root / generationDirectory, missing)) count += entry.is_directory();
        return count;
    };
    WorkerPool pool(3, sources.resources, WorkerPool::CountPolicy::headless);
    std::size_t renamed = 0;
    {
        ChartLoader loader(pool);
        std::stop_source moved;
        std::jthread view([&](std::stop_token test) {
            const auto db = sqlite::open((root / "chart-inventory.sqlite").string().c_str(), SQLITE_OPEN_READWRITE);
            sqlite::check(db.get(), sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), "Hold inventory");
            // A group enters the shared directory just before its activation.
            while (!test.stop_requested() && bundles() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            renamed = bundles();
            moved.request_stop();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            sqlite::check(db.get(), sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr), "Release inventory");
        });
        loader.warmCached(sources, {}, cells, [](const auto&, auto) {}, moved.get_token());
        view.request_stop();
        view.join();
        const auto active = [&] {
            return static_cast<std::size_t>(std::ranges::count_if(cells, [&](const auto& id) {
                return inventory.active("installed", id, false).has_value();
            }));
        };
        for (int i = 0; i < 2000 && active() < renamed; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        require(renamed > 0 && active() >= renamed, "A new view failed the activation of finished cells");
        // One by one, as a batch would release what an earlier batch still holds.
        std::stop_source late;
        std::mutex mutex;
        std::condition_variable_any finished;
        std::jthread watchdog([&](std::stop_token test) {
            std::unique_lock lock(mutex);
            if (!finished.wait_for(lock, test, std::chrono::seconds(60), [] { return false; }) && !test.stop_requested())
                late.request_stop();
        });
        for (std::size_t i = cells.size(); i-- > 0;) {
            loader.warmCached(sources, {}, std::span(cells).subspan(i, 1), [&](const auto& id, auto error) {
                require(!error, "Could not prepare a cancelled cell again: " + id);
            }, late.get_token());
        }
        require(!late.stop_requested(), "A cancelled cell stayed locked");
    }
    for (const auto& id : cells) {
        const auto head = inventory.active("installed", id);
        require(head && head->polygons.size() == 20, "Lost the coverage of an overtaken cell");
    }
}
#endif

// Relaxed commits are visible at once. A sync covers them all, and also rows
// that another process may have left unsynced.
void testRelaxedCommits(const std::filesystem::path& root) {
    using namespace chart;
    std::filesystem::create_directories(root);
    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    const DatasetVersionRef a{"pack", "a", std::string(64, 'a')};
    const DatasetVersionRef b{"pack", "b", std::string(64, 'b')};
    const auto data = completeDataset();
    prep::Session session(true);
    for (const unsigned shards : {1U, 4U}) {
        const auto file = root / ("relaxed-" + std::to_string(shards) + ".sqlite");
        FeatureStore writer(file, FeatureStore::Mode::readWrite,
                            {.inventory = authority, .parallelEncoding = true, .checkpointPages = 8, .shards = shards});
        writer.bindInventory(authority);
        // The cells that the databases hold without their WAL.
        const auto checkpointed = [&] {
            std::int64_t cells = 0;
            for (const auto& entry : std::filesystem::directory_iterator(root)) {
                const auto name = entry.path().filename().string();
                if (!name.starts_with(file.filename().string()) || entry.path().extension() != ".sqlite") continue;
                const auto copy = root / "without-wal";
                std::filesystem::copy_file(entry.path(), copy, std::filesystem::copy_options::overwrite_existing);
                const auto db = sqlite::open(copy.string().c_str(), SQLITE_OPEN_READWRITE);
                const sqlite::Statement table(db.get(), "SELECT 1 FROM sqlite_schema WHERE name='dataset'");
                if (!table.row()) continue;
                const sqlite::Statement count(db.get(), "SELECT count(*) FROM dataset");
                if (count.row()) cells += count.integer(0);
            }
            return cells;
        };
        const auto synced = [&](const auto& use) {
            const auto before = prep::fileSync.calls.load();
            use();
            return prep::fileSync.calls.load() - before;
        };
        writer.relaxCommitSync(true);
        require(writer.stage(a, chartRecords(data)) == FeatureStore::StageResult::written, "Stage relaxed cell");
        const FeatureStore reader(file, FeatureStore::Mode::readOnly);
        require(reader.containsManaged(a), "A relaxed commit was not visible to another connection");
        // The rows of one shard, and the route to it.
        const std::size_t logs = shards > 1 ? 2 : 1;
        require(synced([&] { writer.syncCommits(); }) == logs, "Relaxed commits were not synced");
        require(synced([&] { writer.syncCommits(); }) == 0, "Synced durable commits again");
        require(synced([&] {
            require(writer.stage(a, chartRecords(data)) == FeatureStore::StageResult::retained, "Restage relaxed cell");
            writer.syncCommits();
        }) == logs, "Retained rows were not synced");
        require(synced([&] {
            writer.retainVersion(a);
            writer.syncCommits();
        }) == logs, "A retained version was not synced");
        require(writer.stage(b, chartRecords(data)) == FeatureStore::StageResult::written, "Stage second relaxed cell");
        const auto before = checkpointed();
        writer.checkpoint();
        require(before < 2 && checkpointed() == 2, "Relaxed commits were not checkpointed separately");
        writer.relaxCommitSync(false);
        require(synced([&] { writer.syncCommits(); }) == logs, "Leaving relaxed mode forgot an unsynced commit");
        require(reader.containsManaged(b), "Second relaxed cell is not visible");
    }
    // An initial load keeps a rollback journal, so there is no log to sync.
    FeatureStore initial(root / "initial.sqlite", FeatureStore::Mode::readWrite, {.inventory = authority});
    initial.bindInventory(authority);
    require(initial.beginInitialImport() && initial.stage(a, chartRecords(data)) == FeatureStore::StageResult::written,
            "Stage a cell of an initial load");
    initial.retainVersion(a);
    initial.syncCommits();
    initial.endInitialImport();
    require(initial.containsManaged(a), "Lost the cell of an initial load");
}

// Two publications can rely on the same flush. Neither may continue before it
// is complete.
void testConcurrentCommitSync(const std::filesystem::path& root) {
    using namespace chart;
    std::filesystem::create_directories(root);
    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    FeatureStore writer(root / "features.sqlite", FeatureStore::Mode::readWrite, {.inventory = authority});
    writer.bindInventory(authority);
    const auto data = completeDataset();
    prep::Session session(true);
    writer.relaxCommitSync(true);
    for (int i = 0; i < 100; ++i) {
        const auto name = std::to_string(i);
        writer.stage({"pack", name, std::string(64 - name.size(), 'a') + name}, chartRecords(data));
        const auto before = prep::fileSync.calls.load();
        std::barrier start(2);
        const auto sync = [&] {
            start.arrive_and_wait();
            writer.syncCommits();
            return prep::fileSync.calls.load() > before;
        };
        auto other = std::async(std::launch::async, sync);
        const bool durable = sync();
        require(other.get() && durable, "Returned before another caller had synced the rows");
    }
    writer.relaxCommitSync(false);
}

// Deferred cells share a transaction, but one failing cell must not roll back
// its neighbours, and restoring commits and keeps every staged cell.
void testSharedDeferredCommits(const std::filesystem::path& root) {
    using namespace chart;
    std::filesystem::create_directories(root);
    const auto authority = root / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    const auto file = root / "shared.sqlite";
    const DatasetVersionRef a{"pack", "a", std::string(64, 'a')};
    const DatasetVersionRef b{"pack", "b", std::string(64, 'b')};
    const auto data = completeDataset();
    auto huge = data.features.front();
    huge.attributes.push_back({"huge", std::string(3U << 20, 'x')});
    // Too large to queue, the cell streams on this thread and fails after one row.
    int replays = 0;
    const ChartRecordSource failing{data.metadata, [&](const ChartRecordConsumer& consume) {
        consume(data.features.front());
        if (replays++) throw std::runtime_error("injected feature failure");
        consume(huge);
    }};
    {
        FeatureStore writer(file, FeatureStore::Mode::readWrite, {.inventory = authority, .parallelEncoding = true});
        writer.bindInventory(authority);
        writer.deferCommitSync(true);
        require(writer.stage(a, chartRecords(data)) == FeatureStore::StageResult::written, "stage shared cell");
        bool rejected = false;
        try {
            writer.stage(b, failing);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        require(rejected && replays == 2, "Failing cell did not stream inside the shared transaction");
        writer.commitDeferred();
        {
            const FeatureStore reader(file, FeatureStore::Mode::readOnly);
            require(reader.containsManaged(a) && !reader.containsManaged(b), "A failed cell rolled back its neighbour");
        }
        require(writer.stage(b, chartRecords(data)) == FeatureStore::StageResult::written, "Retry after shared failure");
        writer.deferCommitSync(false);
    }
    const FeatureStore reopened(file, FeatureStore::Mode::readOnly);
    require(reopened.containsManaged(a) && reopened.containsManaged(b), "Deferred commits lost after restore");
}

void testParallelIndexFailure(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    fs::create_directories(root);
    registerGdalDrivers();
    ChartInventoryCell cell;
    cell.source = root / "US5FAIL1.000";
    writeArchiveCell(cell.source, -72);
    cell.fingerprint = encSourcesFingerprint(encSourceFiles({cell.source, {}}), {});

    ChartSources sources;
    sources.offline = true;
    sources.cacheDirectory = root / "cache";
    sources.featureDatabase = sources.cacheDirectory / "features.sqlite";
    sources.meshRequest.verifyFrames = true;
    fs::create_directories(sources.cacheDirectory);
    FeatureStore store(sources.featureDatabase);
    sqlite3* raw{};
    const auto opened = sqlite3_open(sources.featureDatabase.c_str(), &raw);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    require(opened == SQLITE_OK, "could not open parallel index test database");
    require(sqlite3_exec(db.get(), "CREATE TRIGGER fail_index BEFORE INSERT ON dataset_record BEGIN"
                         " SELECT RAISE(ABORT,'test index failure'); END", nullptr, nullptr, nullptr) == SQLITE_OK,
            "could not inject an index failure");

    WorkerPool pool(2, {}, WorkerPool::CountPolicy::headless);
    ChartLoader loader(pool);
    const std::array<const ChartInventoryCell*, 1> cells{&cell};
    const auto prepare = [&] {
        std::exception_ptr failure;
        std::size_t completions = 0;
        loader.warmCached(sources, cells, {}, [&](const auto&, auto error) { ++completions; failure = error; },
                          {}, Priority::visibleChart);
        require(completions == 1, "parallel preparation omitted its completion");
        return failure;
    };
    const auto meshCount = [&] {
        return std::ranges::count_if(fs::recursive_directory_iterator(sources.cacheDirectory),
                                     [](const auto& f) { return f.path().extension() == ".mesh"; });
    };
    const DatasetVersionRef version{cell.source.string(), {}, cell.fingerprint};
    require(prepare() && !store.containsManaged(version) && meshCount() == 0,
            "failed index write published an unindexed mesh or incomplete features");
    require(sqlite3_exec(db.get(), "DROP TRIGGER fail_index", nullptr, nullptr, nullptr) == SQLITE_OK,
            "could not release the index failure");
    require(!prepare() && store.containsManaged(version) && meshCount() == 1,
            "parallel preparation did not recover both artifacts on retry");
}

void testReissuedPickReplay(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    fs::create_directories(root);
    registerGdalDrivers();
    const auto input = root / "US5REISS.000";
    writeArchiveCell(input, -72, "S57_UPDN=2");
    const auto update = root / "US5REISS.001";
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        const char* const options[]{"S57_EXPP=2", "S57_UPDN=3", nullptr};
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> file(
            driver->Create(update.c_str(), 0, 0, 0, GDT_Unknown, options), GDALClose);
        require(file != nullptr, "could not create reissued ENC update");
    }
    auto installed = readChartDataset(input);
    require(installed.metadata.update == "3" && installed.features.size() == 2,
            "reissued fixture must have two normalized records and update three");
    fs::rename(update, root / "US5REISS.003");

    ChartSources sources;
    sources.cacheDirectory = root / "cache";
    sources.featureDatabase = sources.cacheDirectory / "features.sqlite";
    sources.localInputs = {input};
    sources.offline = true;
    const auto authority = sources.cacheDirectory / "chart-inventory.sqlite";
    InventoryStore inventory(authority);
    const DatasetVersionRef version{input.string(), {}, encSourcesFingerprint(encSourceFiles({input, {}}), {})};
    // Model an existing index whose ordinals were assigned by a different
    // preparation pass. A newly portrayed mesh must use those same ordinals.
    std::ranges::reverse(installed.features);
    const auto stage = [&] {
        FeatureStore store(sources.featureDatabase, FeatureStore::Mode::readWrite, {.inventory = authority});
        store.stage(version, installed);
        return store.managedRecordOrder(version).value();
    };
    const auto initialOrder = stage();

    constexpr auto MiB = 1024 * 1024;
    const auto prepare = [&](bool nearby) {
        // The built-in symbols come on top of what preparation may use, and
        // nearby work must leave a quarter of the budget free.
        const auto symbols = BasicSymbols::get().atlas()->opacity.capacity();
        sources.resources = std::make_shared<ResourceManager>(
            ResourceBudgets{.cpuBytes = 12 * MiB + symbols + symbols / 3 + 1, .temporaryBytes = 8 * MiB});
        WorkerPool pool(1, sources.resources);
        ChartLoader loader(pool);
        std::optional<Chart> result;
        const auto receive = [&](Chart chart) { result.emplace(std::move(chart)); };
        if (nearby) {
            ChartInventoryCell cell;
            cell.source = input;
            cell.fingerprint = version.fingerprint;
            loader.prefetchLocal(sources, {&cell}, receive, {});
        } else {
            loader.stream(sources, receive, {}, {});
        }
        require(result && result->generation && result->generation->version() == version &&
                    result->encSource.expectedUpdate == 3,
                "reissued preparation must use the exact indexed update");
        const FeatureStore store(sources.featureDatabase, FeatureStore::Mode::readOnly);
        bool picked = false;
        for (const auto& tile : result->tiles) {
            for (const auto& range : tile.featureRanges) {
                const auto record = store.recordAtOrdinal(version, range.record - 1);
                require(record && record->sourceType == "BOYLAT", "reissued mesh used the wrong pick ordinal");
                picked = true;
            }
        }
        require(picked, "the prepared reissued buoy had no pick range");
        return result->generation->bundle();
    };
    const auto bundle = prepare(false);
    std::optional<fs::path> mesh;
    for (const auto& file : fs::recursive_directory_iterator(bundle / preparedMeshDirectory)) {
        if (file.path().extension() == ".mesh") mesh = file.path();
    }
    require(mesh && mesh->parent_path().filename() == "m" && datasetGenerationFingerprint(mesh->stem().string()),
            "expected one digest for the mesh configuration and selector");
    require(fs::remove(*mesh), "could not discard the reissued test mesh before re-preparation");
    require(prepare(true) == bundle, "nearby re-preparation replaced the reissued source generation");
    const auto oldDefault = *mesh;
    require(fs::is_regular_file(oldDefault), "default mesh was not restored");
    sources.portrayal.safety_depth = 7;
    prepare(false);
    fs::path oldDepth7;
    std::vector<fs::path> manifests;
    for (const auto& file : fs::recursive_directory_iterator(bundle / preparedMeshDirectory)) {
        if (file.path().extension() == ".mesh" && file.path() != oldDefault) {
            require(oldDepth7.empty(), "unexpected third mesh variant");
            oldDepth7 = file.path();
        }
        if (file.path().extension() == ".manifest") manifests.push_back(file.path());
    }
    require(!oldDepth7.empty() && !manifests.empty(), "missing reissued variants or source manifest");

    // Simulate an interruption after rebuilding the same fingerprint in a
    // different order, before publishing any mesh. Both old variants remain.
    {
        sqlite3* raw{};
        require(sqlite3_open(sources.featureDatabase.c_str(), &raw) == SQLITE_OK, "open reissued index");
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        require(sqlite3_exec(raw, "PRAGMA user_version=7", nullptr, nullptr, nullptr) == SQLITE_OK,
                "could not mark the prior chart index obsolete");
    }
    const auto other = root / "another-inventory.sqlite";
    InventoryStore otherInventory(other);
    const auto checkOriginal = [&] {
        sqlite3* raw{};
        require(sqlite3_open_v2(sources.featureDatabase.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK,
                "check rejected rebuild");
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        sqlite3_stmt* stmt{};
        require(sqlite3_prepare_v2(raw, "SELECT user_version, path, (SELECT count(*) FROM dataset_record) "
                                   "FROM pragma_user_version, generation_inventory_path", -1, &stmt, nullptr) == SQLITE_OK,
                "read protected inventory path");
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> row(stmt, sqlite3_finalize);
        require(sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_int(stmt, 0) == 7 &&
                // The index beside its inventory binds it by the relative path.
                authority.filename() == reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)) &&
                sqlite3_column_int(stmt, 2) == 2, "rejected rebuild modified the original index");
    };
    for (const auto& requested : {authority, other, fs::path{}}) {
        bool rejected = false;
        try {
            FeatureStore unexpected(sources.featureDatabase, FeatureStore::Mode::readWrite, {.inventory = requested});
        } catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "obsolete bound index was accepted");
        checkOriginal();
    }
    {
        // Admit the 432 KiB writer but deny its additional 256 KiB inventory.
        auto limited = std::make_shared<ResourceManager>(ResourceBudgets{.cpuBytes = 600 * 1024, .temporaryBytes = 0});
        bool denied = false;
        try {
            FeatureStore writer(sources.featureDatabase, FeatureStore::Mode::readWrite,
                                {.pageCacheKiB = 128, .resources = limited, .inventory = authority});
        } catch (const ResourcePressure&) { denied = true; }
        require(denied && limited->snapshot().peakCpuBytes == 432 * 1024 && limited->snapshot().cpuBytes == 0,
                "bound rebuild failed to reserve and release the writer before reset");
        checkOriginal();
    }
    {
        // A fresh index is an explicit operation. Keep the rejected file intact.
        fs::rename(sources.featureDatabase, root / "obsolete.sqlite");
        auto exact = std::make_shared<ResourceManager>(ResourceBudgets{.cpuBytes = 688 * 1024, .temporaryBytes = 0});
        FeatureStore writer(sources.featureDatabase, FeatureStore::Mode::readWrite,
                            {.pageCacheKiB = 128, .resources = exact, .inventory = authority});
        require(exact->snapshot().cpuBytes == 688 * 1024 && !writer.containsManaged(version),
                "bound rebuild did not reuse the inventory reservation");
    }
    std::ranges::reverse(installed.features);
    require(stage() != initialOrder, "the rebuilt index reused the old record order key");
    {
        FeatureStore reopened(sources.featureDatabase);
        bool rejected = false;
        try { reopened.bindInventory(other); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "index lost its inventory binding across a rebuild");
    }
    require(prepare(false) == bundle, "a stale safety variant changed the active generation");
    {
        const DatasetGeneration pin(sources.cacheDirectory, version, sources.featureDatabase);
        pruneCache(sources.cacheDirectory);
        require(fs::is_regular_file(oldDefault) && fs::is_regular_file(oldDepth7),
                "pruning reclaimed a leased generation's mesh");
    }
    pruneCache(sources.cacheDirectory);
    require(fs::is_regular_file(oldDefault) && !fs::exists(oldDepth7),
            "pruning did not keep the default variant without a replacement");
    sources.portrayal = {};
    require(prepare(true) == bundle && prepare(false) == bundle, "a stale default mesh changed the active generation");
    // A cache named relative to the working directory, as with --cache-dir cache.
    pruneCache(sources.cacheDirectory.lexically_proximate(fs::current_path()));
    require(!fs::exists(oldDefault) && !fs::exists(oldDepth7) &&
            std::ranges::all_of(manifests, [](const auto& file) { return fs::is_regular_file(file); }),
            "pruning kept a superseded mesh or lost an active manifest");
    for (const auto& file : manifests) {
        InventoryRevision head;
        head.cell.fingerprint = version.fingerprint;
        head.generationManifest = file.lexically_relative(sources.cacheDirectory);
        require(localGenerationAvailable(sources.cacheDirectory, head),
                "pruning a historical mesh hid its reindexed generation");
    }
    std::size_t meshes = 0;
    for (const auto& file : fs::recursive_directory_iterator(bundle / preparedMeshDirectory)) {
        if (file.path().extension() == ".mesh") ++meshes;
    }
    require(meshes == 2 && prepare(false) == bundle, "pruning disturbed the current safety variants");
}

void testArchiveReconciliation(const std::filesystem::path& root) {
    using namespace chart;
    namespace fs = std::filesystem;
    fs::create_directories(root);
    registerGdalDrivers();
    const auto dropped = root / "US5DROP0.000";
    const auto kept = root / "US5KEEP0.000";
    const auto broken = root / "US5FAIL0.000";
    writeArchiveCell(dropped, -72);
    writeArchiveCell(kept, -71);
    std::ofstream(broken) << "Not an ENC";
    const auto archive = fs::canonical(root) / "local.zip";
    const auto replace = [&](std::initializer_list<fs::path> cells) {
        const auto staged = root / "replacement.zip";
        std::unique_ptr<void, decltype(&CPLCloseZip)> zip(CPLCreateZip(staged.c_str(), nullptr), CPLCloseZip);
        require(zip != nullptr, "could not create archive fixture");
        for (const auto& cell : cells) {
            std::ifstream input(cell, std::ios::binary);
            const std::string bytes(std::istreambuf_iterator<char>(input), {});
            require(!bytes.empty() && CPLCreateFileInZip(zip.get(), cell.filename().c_str(), nullptr) == CE_None &&
                    CPLWriteFileInZip(zip.get(), bytes.data(), static_cast<int>(bytes.size())) == CE_None &&
                    CPLCloseFileInZip(zip.get()) == CE_None, "could not write archive fixture member");
        }
        require(CPLCloseZip(zip.release()) == CE_None, "could not close archive fixture");
        fs::rename(staged, archive);
    };
    ChartSources sources;
    sources.cacheDirectory = root / "cache";
    sources.featureDatabase = sources.cacheDirectory / "features.sqlite";
    sources.localInputs = {archive};
    sources.offline = true;
    replace({kept, broken, dropped});
    constexpr std::size_t inventoryBytes = 3 * 1024 * 1024;
    ResourceManager discoveryResources({.temporaryBytes = inventoryBytes});
    auto held = discoveryResources.tryReserve(ResourceKind::preparation, inventoryBytes);
    require(held.has_value(), "could not reserve the inventory fixture's working memory");
    const std::array aliases{archive, archive.parent_path() / "." / archive.filename()};
    auto local = discoverLocalChartInventory(aliases, sources.cacheDirectory, {}, &discoveryResources);
    require(local.cells.empty() && local.errors.empty() && local.deferred.size() == 3,
            "temporary inventory pressure should defer each archive member once");
    const auto retry = [&](std::stop_token token = {}) {
        return retryLocalChartInventory(local, sources.cacheDirectory, token, &discoveryResources);
    };
    require(retry() == InventoryRetry::deferred && local.deferred.front().member == broken.filename() &&
            local.deferred.back().member == dropped.filename(),
            "a blocked chart inventory retry should give other members a turn");
    std::stop_source stopped;
    stopped.request_stop();
    bool discoveryCanceled = false;
    try {
        static_cast<void>(retry(stopped.get_token()));
    } catch (const std::runtime_error&) {
        discoveryCanceled = true;
    }
    require(discoveryCanceled && local.deferred.size() == 3 && local.deferred.front().member == broken.filename() &&
            local.errors.empty(), "cancellation should preserve deferred discovery without reporting a failure");
    held.reset();
    require(retry() == InventoryRetry::failed && local.errors.size() == 1 &&
            retry() == InventoryRetry::added && retry() == InventoryRetry::added &&
            retry() == InventoryRetry::idle && local.errors.size() == 1,
            "discovery retry should recover valid members and discard an invalid member after one decode");
    require(local.cells.size() == 2 && local.cells[0].member == dropped.filename() &&
            local.cells[0].archiveIndex == 0 && local.cells[1].member == kept.filename() &&
            local.cells[1].archiveIndex == 2 && local.cells[0].id() != local.cells[1].id(),
            "discovery retries should preserve each valid member's identity and archive order");
    replace({dropped, kept});

    fs::create_directories(sources.cacheDirectory);
    FeatureStore legacy(sources.featureDatabase);
    const auto fingerprint = encSourcesFingerprint({archive}, {});
    ChartDataset previous;
    previous.metadata.cell = "US5DROP0";
    const OGRPoint mark(-72, 40.5);
    previous.features.push_back(feature("legacy", "Old standalone mark", &mark));
    legacy.replace(archive.string(), dropped.filename().string(), fingerprint, previous);
    legacy.replace(archive.string(), "LEGACY.000", std::string(64, 'a'), previous);
    const FeatureStore reader(sources.featureDatabase, FeatureStore::Mode::readOnly);
    WorkerPool pool(2);
    ChartLoader loader(pool);
    const auto import = [&](const std::function<void(Chart)>& receive, std::stop_token stop = {}) {
        loader.stream(sources, receive, {}, stop);
    };
    std::shared_ptr<const DatasetGeneration> pinned;
    import([&](Chart chart) {
        require(chart.generation != nullptr, "archive member is missing its generation");
        require(fs::is_regular_file(chart.generation->bundle() / ".source.lock"),
                "Local members must retain their common archive staging lock");
        if (chart.generation->version().member == dropped.filename()) pinned = chart.generation;
    });
    require(pinned && reader.metadata(pinned->version()) && reader.metadata(archive.string(), dropped.filename().string()) &&
            !reader.metadata(archive.string(), "LEGACY.000"), "first validated import did not install exactly the archive members");

    replace({kept, broken});
    bool rejected = false;
    try {
        import([](Chart) {});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected && reader.metadata(archive.string(), dropped.filename().string()),
            "an invalid replacement retired an installed member");

    replace({kept});
    std::stop_source cancel;
    import([&](Chart) { cancel.request_stop(); }, cancel.get_token());
    require(reader.metadata(archive.string(), dropped.filename().string()).has_value(),
            "a canceled replacement retired an installed member");

    rejected = false;
    try {
        import([&](Chart) { replace({dropped, kept}); });
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected && reader.metadata(archive.string(), dropped.filename().string()),
            "a superseded archive import retired a member of its successor");

    replace({kept});
    import([](Chart) {});
    require(!reader.metadata(archive.string(), dropped.filename().string()) &&
            reader.metadata(archive.string(), kept.filename().string()) && reader.metadata(pinned->version()),
            "a complete replacement did not retire its dropped member while preserving pinned reads");
    const auto indexed = reader.search({});
    require(!indexed.empty() && std::ranges::all_of(indexed, [&](const FeatureSearchResult& result) {
        return result.datasetVersion().member == kept.filename();
    }), "unversioned feature search kept retired or legacy archive rows");
}

} // namespace

int main(int argc, char** argv) {
    // Produce the synthetic cross-platform fixture once with the real S-57
    // loader and compiler. Consumers have no compiler linked into them.
    if (argc == 3 && std::string_view(argv[1]) == "--pack-reference") {
        const auto cache = std::filesystem::absolute(argv[2]);
        require(std::filesystem::create_directory(cache), "Expected a fresh cache directory");
        testNoaaInitialImport(cache);
        return 0;
    }
    if (argc != 1) return 2;
    auto directory = (std::filesystem::temp_directory_path() / "chart-features-XXXXXX").string();
    if (!mkdtemp(directory.data())) return 1;
    int code = 0;
    try {
        const std::filesystem::path root(directory);
        testVocabularyOwnership();
        testCompactCodec();
        testPackedRecords();
        testExtendedPacking();
        testEdgeReferences();
        testPayloadCompression();
        testDerivedBoundaries(root / "derived-boundaries");
        testCompactForms(root / "compact-forms");
        testShardCompletion(root / "shard-completion");
        testBoundariesAndSearch(root / "boundary.sqlite");
        testNewDatabaseDirectory(root / "new" / "nested" / "features.sqlite");
        run(root / "features.sqlite");
        testRoundTrip(root / "roundtrip.sqlite");
        testSemanticReads(root / "semantic.sqlite");
        testExactSpatialGeometry(root / "exact.sqlite");
        testMisplacedObjects(root / "misplaced.sqlite");
        testSharedS57FeatureName(root / "shared-s57-name.sqlite");
        testSchemaRejection(root / "schema");
        testCacheRelocation(root / "relocation", 1);
        testCacheRelocation(root / "sharded-relocation", 4);
        testReplayBudget(root / "replay-budget.sqlite");
        testManagedPublication(root / "generation-test");
        testManagedPublication(root / "sharded-publication", 4);
        testNearbyProjection(root / "nearby.sqlite");
        testGeographicShards(root / "arm-layout", 4);
        testGeographicShards(root / "x64-layout", 8);
        testInitialImport(root / "initial-import");
        testInitialImport(root / "parallel-import", true);
        testInitialImport(root / "sharded-import", true, 8);
        testParallelEncoding(root / "parallel-encoding");
        testStreamedGeneration(root / "streamed-generation-test");
        testRecordOverflow(root / "overflow");
        testNoaaInitialImport(root / "noaa-initial");
        testNoaaBatchedImport(root / "noaa-batched");
        testSharedDeferredCommits(root / "shared-deferred");
        testBackgroundPublication(root / "background-publication");
#ifdef __linux__
        testOvertakenPublication(root / "overtaken-publication");
#endif
        testRelaxedCommits(root / "relaxed-commits");
        testConcurrentCommitSync(root / "concurrent-sync");
        testParallelIndexFailure(root / "parallel-index-failure");
        testReissuedPickReplay(root / "reissued-pick-replay");
        testArchiveReconciliation(root / "archive-reconciliation");
        testManagedAdoption(root / "adoption-test");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        code = 1;
    }
    std::filesystem::remove_all(directory);
    return code;
}
