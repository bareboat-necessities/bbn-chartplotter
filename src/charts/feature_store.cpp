/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "cache/preparation_profile.hpp"
#include "cache/cache_paths.hpp"
#include "charts/feature_store.hpp"
#include "charts/feature_payload.hpp"
#include "charts/cached_preparation.hpp"
#include "charts/inventory_store.hpp"
#include "charts/osea_product.hpp"
#include "charts/spatial_partition.hpp"
#include "enc/feature_model_codec.hpp"
#include "enc/packed_geometry.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/xxhash64.hpp"

#include <cpl_string.h>
#include <ogr_geometry.h>
#include <ogr_spatialref.h>
#include "sqlite/sqlite.hpp"

#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <future>
#include <iostream>
#include <syncstream>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <semaphore>
#include <numbers>
#include <numeric>
#include <span>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace chart {
namespace {

constexpr int applicationId = 0x42424E46; // BBNF
// Nullable decoded length marks a losslessly packed geometry.
// Schema 10 may store an OSEA boundary as runs of its owner's rings. Schema 11
// compresses payloads with fixed dictionaries, packs soundings and multipart
// geometry, and may store S-57 feature lines and rings as runs of the cell's
// edges. Schema 9 and 10 stores remain readable and writable in their forms.
constexpr int schemaVersion = 11;
constexpr int boundarySchemaVersion = 10;
constexpr int priorSchemaVersion = 9;
static_assert(static_cast<int>(RecordKind::feature) == 0 && static_cast<int>(RecordKind::information) == 1 &&
              static_cast<int>(RecordKind::spatial) == 2);
constexpr double radians = std::numbers::pi / 180;
constexpr double earthRadiusMetres = 6371008.8;
constexpr double metresPerNm = 1852;

using sqlite::execute;
using sqlite::Transaction;

using feature_model_codec::invalidModel;
using feature_model_codec::View;

// Pack only canonical decimal primitive IDs. The prefix is part of the ID,
// independent of an optional or conflicting target layer.
constexpr auto primitives = [] {
    // The low nibble is a wire ID, independent of declaration order.
    std::array<std::string_view, 10> names{};
    names[0] = "IsolatedNode:";
    names[1] = "ConnectedNode:";
    names[2] = "Edge:";
    names[3] = "Face:";
    names[4] = "Point:";
    names[5] = "Point3D:";
    names[6] = "MultiPoint:";
    names[7] = "MultiPoint3D:";
    names[8] = "Curve:";
    names[9] = "Surface:";
    return names;
}();

std::optional<sqlite3_int64> primitiveId(std::string_view text) {
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        if (!text.starts_with(primitives[i])) continue;
        text.remove_prefix(primitives[i].size());
        if (text.empty() || (text.size() > 1 && text.front() == '0')) break;
        std::uint32_t id{};
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
        if (error != std::errc{} || end != text.data() + text.size()) break;
        return static_cast<sqlite3_int64>(id) * 16 + i;
    }
    return {};
}

struct ReadStatements : sqlite::Pool {
    static constexpr std::size_t limit = 96 * 1024;
    ReadStatements() : Pool(limit) {}
};

class Statement : public sqlite::Statement {
public:
    using sqlite::Statement::Statement;
    // Geometry is the last parameter. Consume it synchronously while the
    // replay record is alive, avoiding a second copy of large OSEA surfaces.
    void runWithGeometry(int index, View geometry) const {
        if (geometry.empty()) {
            bindNull(index);
            run();
            return;
        }
        sqlite::check(sqlite3_db_handle(get()),
            sqlite3_bind_blob64(get(), index, geometry.data(), geometry.size(), SQLITE_STATIC),
            "Bind chart geometry");
        try {
            run();
        } catch (...) {
            // run() normally resets and clears all bindings. A failed step
            // must drop the borrowed span before the replay unwinds too.
            sqlite3_reset(get());
            sqlite3_clear_bindings(get());
            throw;
        }
    }
    // A negative decoded size marks a boundary derived from `owner`, the
    // packed geometry of the preceding record.
    serde::Buffer geometry(int index, int decodedSize, int owner = -1) const {
        if (null(decodedSize)) return blob(index);
        const auto size = integer(decodedSize);
        if (size >= 0) return packed_geometry::unpack(bytes(index), size);
        if (owner < 0 || null(owner)) invalidModel();
        return packed_geometry::unpack(packed_geometry::restore(bytes(index), bytes(owner)), -size);
    }
    void bindSymbol(int index, std::string_view value) const {
        if (const auto id = storage::symbol(value)) bind(index, static_cast<sqlite3_int64>(id));
        else bind(index, value);
    }
    void bindId(int index, RecordKind kind, std::string_view value) const {
        if (kind == RecordKind::spatial) {
            if (const auto id = primitiveId(value)) return bind(index, *id);
        }
        bind(index, value);
    }
    // SQLite normalizes -0 and NaNs. Escape those values to their exact
    // binary representation. Ordinary bounds remain usable as SQL numbers.
    void bindExact(int index, double number) const {
        if (std::isfinite(number) && (number != 0 || !std::signbit(number))) return bind(index, number);
        feature_model_codec::ModelWriter writer;
        writer.number(number);
        bind(index, writer.data());
    }
    double exact(int index) const {
        if (type(index) != SQLITE_BLOB) return real(index);
        feature_model_codec::ModelReader reader(bytes(index));
        const auto result = reader.number();
        reader.finish();
        return result;
    }
    std::string_view literal(int index) const {
        if (null(index)) invalidModel();
        return textView(index);
    }
    storage::Symbol symbolId(int index) const {
        const auto id = integer(index);
        if (id <= 0 || id >= storage::firstExtension) invalidModel();
        return static_cast<storage::Symbol>(id);
    }
    std::string_view symbolView(int index) const {
        return type(index) == SQLITE_INTEGER
            ? storage::spelling(symbolId(index)) : literal(index);
    }
    FeatureName name(int index) const {
        return type(index) == SQLITE_INTEGER
            ? storage::sharedName(symbolId(index)) : FeatureName(literal(index));
    }
    std::string symbol(int index) const {
        return std::string(symbolView(index));
    }
    std::string identifier(int index) const {
        if (type(index) != SQLITE_INTEGER) return text(index);
        const auto id = integer(index);
        if (id < 0 || id / 16 > UINT32_MAX || static_cast<std::size_t>(id % 16) >= primitives.size()) invalidModel();
        return std::string(primitives[id % 16]) + std::to_string(id / 16);
    }
};

// Sizes read from the cache must be validated before multiplication or
// addition, including the expanded cost of encoded IDs and linked geometry.
std::size_t recordWorkspace(const Statement& row, std::size_t bytes, std::initializer_list<std::size_t> factors) {
    int column = 0;
    for (const auto factor : factors) {
        const auto value = row.integer(column++);
        if (value < 0 || static_cast<std::uint64_t>(value) >
                (std::numeric_limits<std::size_t>::max() - bytes) / factor) invalidModel();
        bytes += static_cast<std::size_t>(value) * factor;
    }
    return bytes;
}

sqlite3_int64 scalar(sqlite3* db, const char* sql) {
    const Statement statement(db, sql);
    return statement.row() ? statement.integer(0) : 0;
}

std::filesystem::path databaseDirectory(sqlite3* db) {
    const char* name = sqlite3_db_filename(db, "main");
    if (!name || !*name) return {};
    const auto directory = pathFromPortableText(name).parent_path();
    std::error_code error;
    auto canonical = std::filesystem::weakly_canonical(directory, error);
    return error ? directory : canonical;
}

// An index inside the cache binds its inventory by the path relative to the
// index, so the whole cache can move. An index elsewhere keeps the absolute
// path, so that moving only the index does not claim another cache.
std::string inventoryBinding(sqlite3* db, const std::filesystem::path& inventory) {
    const auto directory = databaseDirectory(db);
    const auto cache = inventory.parent_path();
    if (!directory.empty() && (directory == cache || !pathWithin(directory, cache).empty())) {
        return portablePathText(inventory.lexically_relative(directory));
    }
    return portablePathText(inventory);
}

// The inventory that the index is bound to, if any.
std::optional<std::filesystem::path> readBinding(sqlite3* db) {
    const Statement row(db, "SELECT path FROM generation_inventory_path");
    if (!row.row()) return {};
    const auto stored = row.text(0);
    if (row.row()) throw std::runtime_error("Chart feature database already belongs to a different generation inventory");
    if (absolutePathText(stored)) return pathFromPortableText(stored);
    return (databaseDirectory(db) / pathFromPortableText(stored).make_preferred()).lexically_normal();
}

bool sameFile(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code error;
    return std::filesystem::equivalent(a, b, error) && !error;
}

// The inventory owns publication and rollback independently of the disposable
// chart index. Never let another cache claim an index during a rebuild.
void verifyInventory(sqlite3* db, const std::filesystem::path& expected, bool requireBinding = false) {
    const auto binding = readBinding(db);
    if (!binding) {
        if (requireBinding) throw std::runtime_error("Chart feature database has no generation inventory");
        return;
    }
    if (expected.empty() || !sameFile(*binding, expected)) {
        throw std::runtime_error("Chart feature database already belongs to a different generation inventory");
    }
}

void checkInventoryVersion(sqlite3* db, const char* query) {
    if (scalar(db, query) != InventoryStore::schemaVersion) {
        throw std::runtime_error("Unsupported chart inventory version. Use a fresh cache directory.");
    }
}

void checkInventoryFile(const std::filesystem::path& path) {
    auto inventory = sqlite::open(platform::narrow(path).c_str(), SQLITE_OPEN_READONLY);
    checkInventoryVersion(inventory.get(), "PRAGMA user_version");
}

// A new database takes schema `created`.
void initialize(sqlite3* db, FeatureStore::Mode mode, const std::filesystem::path& inventory, unsigned shards,
                sqlite3_int64 created = schemaVersion) {
    const auto requireCurrent = [&] {
        const auto version = scalar(db, "PRAGMA user_version");
        if (scalar(db, "PRAGMA application_id") != applicationId ||
            version < priorSchemaVersion || version > schemaVersion) {
            throw std::runtime_error("Incompatible chart feature index " + std::string(sqlite3_db_filename(db, "main")) +
                                     ". Use a new --feature-db path and run --offline --prepare-cached.");
        }
    };
    if (mode != FeatureStore::Mode::readWrite) {
        requireCurrent();
        if (!inventory.empty()) verifyInventory(db, inventory, true);
        if (mode == FeatureStore::Mode::maintenance) {
            execute(db, "PRAGMA foreign_keys = ON");
            execute(db, "PRAGMA synchronous = FULL");
        }
        return;
    }
    // Recheck under the writer lock in case another process created the index.
    execute(db, "PRAGMA foreign_keys = ON");
    {
        Transaction transaction(db);
        if (scalar(db, "PRAGMA application_id") == 0 && scalar(db, "PRAGMA user_version") == 0 &&
            scalar(db, "SELECT count(*) FROM sqlite_schema") == 0) {
            // Symbol and identity columns deliberately have no affinity.
            // SQLite distinguishes an integer code from literal text, even
            // for extensions spelled like decimal numbers.
            execute(db, R"sql(
                CREATE TABLE dataset (
                    id INTEGER PRIMARY KEY, source TEXT NOT NULL, member TEXT NOT NULL, fingerprint TEXT NOT NULL,
                    cell TEXT NOT NULL, standard NOT NULL, edition TEXT NOT NULL, update_number TEXT NOT NULL,
                    producer TEXT NOT NULL, horizontal_crs NOT NULL, depth_units NOT NULL, elevation_units NOT NULL,
                    depth_datum NOT NULL, elevation_datum NOT NULL, compilation_scale INTEGER NOT NULL,
                    usage_band INTEGER NOT NULL, source_attributes BLOB NOT NULL, managed INTEGER NOT NULL,
                    attribute_workspace INTEGER NOT NULL, record_count INTEGER NOT NULL DEFAULT 0,
                    extensions BLOB, record_order INTEGER NOT NULL DEFAULT 0, search_digest INTEGER NOT NULL DEFAULT 0,
                    UNIQUE (source, member, fingerprint)
                );
                CREATE TABLE generation_inventory_path (path TEXT NOT NULL);
                CREATE TABLE dataset_record (
                    id INTEGER PRIMARY KEY, dataset_id INTEGER NOT NULL REFERENCES dataset(id) ON DELETE CASCADE,
                    ordinal INTEGER NOT NULL, record_kind INTEGER NOT NULL CHECK (record_kind IN (0, 1, 2)),
                    source_id NOT NULL, source_type NOT NULL, type NOT NULL, conversion NOT NULL, name TEXT,
                    west REAL, south REAL, east REAL, north REAL, scale_minimum REAL NOT NULL, scale_maximum REAL NOT NULL,
                    workspace INTEGER NOT NULL CHECK (workspace BETWEEN 0 AND 268435456),
                    header_bytes INTEGER NOT NULL, owner INTEGER, payload BLOB, geometry BLOB, wkb_bytes INTEGER,
                    CHECK ((owner IS NULL) <> (payload IS NULL)), UNIQUE (dataset_id, ordinal)
                );
                CREATE INDEX dataset_record_identity ON dataset_record (dataset_id, record_kind, source_id);
                CREATE INDEX feature_type ON dataset_record (type) WHERE name IS NOT NULL;
                CREATE INDEX feature_source_type ON dataset_record (source_type) WHERE name IS NOT NULL;
                CREATE TABLE dataset_link (
                    dataset_id INTEGER NOT NULL, record_ordinal INTEGER NOT NULL, ordinal INTEGER NOT NULL,
                    target_kind INTEGER NOT NULL CHECK (target_kind IN (0, 1, 2)), target_layer NOT NULL,
                    target_id NOT NULL, association NOT NULL, role NOT NULL,
                    PRIMARY KEY (dataset_id, record_ordinal, ordinal),
                    FOREIGN KEY (dataset_id, record_ordinal) REFERENCES dataset_record(dataset_id, ordinal)
                        ON DELETE CASCADE
                ) WITHOUT ROWID;
                CREATE VIRTUAL TABLE feature_extent USING rtree(id, west, east, south, north);
                CREATE VIRTUAL TABLE feature_text USING fts5(type, source_type, name, attributes, content='');
            )sql");
            // Readers opening the root must never see an empty standalone
            // store between schema creation and layout publication.
            if (shards > 1) {
                execute(db, "CREATE TABLE feature_layout(count INTEGER NOT NULL);"
                            "CREATE TABLE feature_route(cell TEXT PRIMARY KEY, shard INTEGER NOT NULL,"
                            " weight INTEGER NOT NULL) WITHOUT ROWID");
                execute(db, ("INSERT INTO feature_layout VALUES(" + std::to_string(shards) + ")").c_str());
            }
            execute(db, ("PRAGMA application_id = " + std::to_string(applicationId)).c_str());
            execute(db, ("PRAGMA user_version = " + std::to_string(created)).c_str());
        }
        requireCurrent();
        if (!inventory.empty()) {
            verifyInventory(db, inventory);
            checkInventoryFile(inventory);
            const Statement bind(db, "INSERT INTO generation_inventory_path SELECT ?1 "
                                     "WHERE NOT EXISTS (SELECT 1 FROM generation_inventory_path)");
            bind.bind(1, inventoryBinding(db, inventory));
            bind.run();
        }
        transaction.commit();
    }
    execute(db, "PRAGMA journal_mode = WAL");
    execute(db, "PRAGMA synchronous = FULL");
}

void setDatasetView(sqlite3* db, bool attached) {
    execute(db, "DROP VIEW IF EXISTS temp.visible_dataset");
    if (!attached) {
        execute(db, "CREATE TEMP VIEW visible_dataset AS SELECT * FROM main.dataset");
        return;
    }
    // Probe revision_source_version first, then head_active. Without the
    // join order SQLite can walk every installed head once per dataset.
    const auto view = R"sql(
        CREATE TEMP VIEW visible_dataset AS SELECT d.* FROM main.dataset d
        WHERE EXISTS (
            SELECT 1 FROM generation_inventory.revision r CROSS JOIN generation_inventory.head h ON h.active = r.id
            WHERE h.collection = 'installed' AND r.source = d.source AND r.member = d.member
              AND r.fingerprint = d.fingerprint)sql" + currentProductSql() + R"sql(
        ) OR (d.managed <> 1 AND NOT EXISTS (
            SELECT 1 FROM generation_inventory.revision r CROSS JOIN generation_inventory.head h ON h.active = r.id
            WHERE h.collection = 'installed' AND r.source = d.source AND r.member = d.member
        ) AND (d.member='' OR NOT EXISTS (
            SELECT 1 FROM generation_inventory.catalogue c WHERE c.collection='local-archive:' || d.source
        )))
    )sql";
    execute(db, view.c_str());
}

// Take the inventory snapshot first. Every generation referenced by that
// snapshot was durably staged before the head changed, so the later feature
// snapshot can always see its rows.
class ActiveRead {
public:
    ActiveRead(sqlite3* db, bool attached, std::stop_token stop = {}) : db_(db) {
        if (stop.stop_requested()) {
            db_ = nullptr;
            return;
        }
        if (!attached) {
            execute(db_, "BEGIN");
            try {
                const Statement data(db_, "SELECT id FROM main.dataset LIMIT 1");
                static_cast<void>(data.row());
            } catch (...) {
                close();
                throw;
            }
            return;
        }
        const auto lock = std::string(sqlite3_db_filename(db_, "generation_inventory")) + ".read.lock";
        const auto lease = chart::platform::open(lock, O_RDONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lease < 0) throw std::system_error(errno, std::generic_category(), "Open inventory snapshot lock");
        try {
            const int mode = LOCK_SH | (stop.stop_possible() ? LOCK_NB : 0);
            while (chart::platform::flock(lease, mode) != 0) {
                const int failure = errno;
                if (stop.stop_requested()) {
                    chart::platform::close(lease);
                    db_ = nullptr;
                    return;
                }
                if (failure == EINTR) continue;
                if (stop.stop_possible() && failure == EWOULDBLOCK) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }
                throw std::system_error(failure, std::generic_category(), "Lock inventory snapshot");
            }
            execute(db_, "BEGIN");
            const Statement head(db_, "SELECT active FROM generation_inventory.head LIMIT 1");
            static_cast<void>(head.row());
            const Statement data(db_, "SELECT id FROM main.dataset LIMIT 1");
            static_cast<void>(data.row());
        } catch (...) {
            chart::platform::close(lease);
            close();
            throw;
        }
        chart::platform::close(lease);
    }
    ActiveRead(ActiveRead&& other) noexcept : db_(std::exchange(other.db_, nullptr)) {}
    ActiveRead& operator=(ActiveRead&&) = delete;
    ~ActiveRead() { close(); }

    void close() noexcept {
        if (auto* db = std::exchange(db_, nullptr)) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }

private:
    sqlite3* db_;
};

void quoted(std::string& result, std::string_view text) {
    constexpr std::string_view hex = "0123456789abcdef";
    result += '"';
    for (unsigned char character : text) {
        if (character == '"' || character == '\\') {
            result += '\\';
        } else if (character < 0x20) {
            result += "\\u00";
            result += hex[character >> 4];
            result += hex[character & 0xf];
            continue;
        }
        result += static_cast<char>(character);
    }
    result += '"';
}

template<class T>
void jsonValue(std::string& result, const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
        quoted(result, value);
    } else if constexpr (std::is_same_v<T, std::monostate>) {
        result += "null";
    } else if constexpr (std::is_same_v<T, bool>) {
        result += value ? "true" : "false";
    } else if constexpr (std::is_arithmetic_v<T>) {
        char text[64];
        const auto converted = std::to_chars(std::begin(text), std::end(text), value);
        if (std::isfinite(value) && converted.ec == std::errc{}) result.append(text, converted.ptr);
        else result += "null";
    } else {
        result += '[';
        bool comma = false;
        for (const auto& item : value) {
            if (comma) result += ',';
            jsonValue(result, item);
            comma = true;
        }
        result += ']';
    }
}

void appendAttributesJson(std::string& result, const std::vector<FeatureAttribute>& attributes) {
    result += '{';
    const auto first = result.size();
    for (const auto& attribute : attributes) {
        if (result.size() > first) result += ',';
        quoted(result, attribute.code);
        result += ':';
        std::visit([&](const auto& value) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(value)>, std::shared_ptr<const SharedField>>) {
                jsonValue(result, value);
            }
        }, attribute.value());
    }
    result += '}';
}

std::string attributesJson(const std::vector<FeatureAttribute>& attributes) {
    std::string result;
    appendAttributesJson(result, attributes);
    return result;
}

using feature_model_codec::Bytes;
using feature_model_codec::ModelReader;
using feature_model_codec::ModelWriter;
using feature_model_codec::Extensions;
using feature_model_codec::ExtensionView;
using feature_model_codec::fieldWorkspace;

RecordKind recordKind(sqlite3_int64 value) {
    if (value < 0 || value > static_cast<sqlite3_int64>(RecordKind::spatial)) invalidModel();
    return static_cast<RecordKind>(value);
}

// Reads the stored payload and geometry forms that need more than their own
// column. The forms of a connection serve one operation at a time. The first
// compressed payload charges the decompressor to `charge`.
class StoredForms {
public:
    // The decompressor is charged as decompression memory, the edge cache to
    // the connection's `cache` reservation.
    explicit StoredForms(ResourceManager* resources = nullptr, ResourceReservation* cache = nullptr)
        : resources_(resources), charge_(cache) {}

    // While a scope reads many records from one read snapshot, keep the
    // edges they reference. Dataset IDs can be reused after the snapshot.
    class EdgeScope {
    public:
        explicit EdgeScope(StoredForms& forms) : forms_(forms.caching_ ? nullptr : &forms) {
            if (forms_) forms_->caching_ = true;
        }
        EdgeScope(const EdgeScope&) = delete;
        EdgeScope& operator=(const EdgeScope&) = delete;
        ~EdgeScope() {
            if (forms_) forms_->stopCaching();
        }
    private:
        StoredForms* forms_;
    };

    // The model payload. A decompressed one stays valid until the next call.
    View payload(View stored) {
        if (feature_payload::compressed(stored) && resources_ && !decompression_) {
            decompression_ = resources_->tryReserve(ResourceKind::decompression,
                feature_payload::Decompressor::heapBytes() + feature_payload::sharedDecompressionBytes());
            if (!decompression_) throw ResourcePressure("Chart feature payload decompression");
        }
        try {
            return payloads_.load(stored);
        } catch (const std::runtime_error&) {
            // A frame rejected before the decoder exists leaves no decoder to charge.
            if (!payloads_.active()) decompression_.reset();
            invalidModel();
        }
    }

    // Decoded WKB like Statement::geometry. `dataset` and `ordinal` are the
    // record's columns. An edge-referenced record reads the edges it names
    // from the same connection, and so from the same read snapshot while
    // `row` is active. Restoring needs at most twice its WKB size.
    serde::Buffer geometry(const Statement& row, int index, int decodedSize, int owner, int dataset, int ordinal) {
        const auto stored = row.bytes(index);
        if (row.null(decodedSize) || row.integer(decodedSize) < 0 || stored.empty() ||
            stored.front() != packed_geometry::edgeMarker) return row.geometry(index, decodedSize, owner);
        const auto bytes = row.integer(decodedSize);
        if (bytes < 21 || bytes > static_cast<sqlite3_int64>(packed_geometry::maxBytes)) invalidModel();
        auto* db = sqlite3_db_handle(row.get());
        const auto id = row.integer(dataset);
        serde::Writer wkb(static_cast<std::size_t>(bytes));
        // The decoded edge points outlive this record only in a charged scan.
        const struct Trim {
            StoredForms& forms;
            ~Trim() {
                if (!forms.cacheCharged_ || forms.points_.capacity() > scratchPoints)
                    std::vector<packed_geometry::detail::Point>{}.swap(forms.points_);
            }
        } trim{*this};
        const auto edge = [&](std::int64_t target, std::size_t limit) { return this->edge(db, id, target, limit); };
        if (!packed_geometry::restoreEdges<true>(stored, row.integer(ordinal), edge, wkb) ||
            wkb.data().size() != static_cast<std::size_t>(bytes)) invalidModel();
        return std::move(wkb).take();
    }

private:
    // A charged scan keeps at most this many decoded edge points between
    // records. It charges them with its edge cache.
    static constexpr std::size_t scratchPoints = 4096;

    // Packed edges of one dataset, by ordinal. A full cache starts over.
    class EdgeCache {
    public:
        static constexpr std::size_t maxBytes = packed_geometry::EdgeIndex::maxBytes;
        static constexpr std::size_t maxEntries = 4096;
        static constexpr std::size_t heapBytes = maxBytes + 2 * maxEntries * 16;

        std::optional<View> find(sqlite3_int64 dataset, sqlite3_int64 ordinal) const {
            if (dataset != dataset_ || slots_.empty()) return std::nullopt;
            for (auto i = slot(ordinal);; i = (i + 1) & (slots_.size() - 1)) {
                if (slots_[i].ordinal < 0) return std::nullopt;
                if (slots_[i].ordinal == ordinal) return View(store_.data() + slots_[i].offset, slots_[i].size);
            }
        }
        void insert(sqlite3_int64 dataset, sqlite3_int64 ordinal, View packed) {
            if (packed.size() > packed_geometry::EdgeIndex::maxLineBytes) return;
            if (dataset != dataset_ || entries_ == maxEntries || store_.size() + packed.size() > maxBytes) {
                store_.clear();
                slots_.assign(2 * maxEntries, Slot{});
                entries_ = 0;
                dataset_ = dataset;
                store_.reserve(maxBytes);
            }
            auto i = slot(ordinal);
            while (slots_[i].ordinal >= 0) i = (i + 1) & (slots_.size() - 1);
            slots_[i] = {ordinal, static_cast<std::uint32_t>(store_.size()), static_cast<std::uint32_t>(packed.size())};
            store_.insert(store_.end(), packed.begin(), packed.end());
            ++entries_;
        }
        void release() { *this = {}; }
    private:
        struct Slot {
            sqlite3_int64 ordinal{-1};
            std::uint32_t offset{}, size{};
        };
        static_assert(sizeof(Slot) == 16);
        std::size_t slot(sqlite3_int64 ordinal) const {
            return static_cast<std::size_t>(static_cast<std::uint64_t>(ordinal) * 0x9e3779b97f4a7c15ULL >> 40) &
                   (slots_.size() - 1);
        }
        sqlite3_int64 dataset_{-1};
        std::vector<std::uint8_t> store_;
        std::vector<Slot> slots_;
        std::size_t entries_{};
    };
    static constexpr std::size_t cacheBytes =
        EdgeCache::heapBytes + scratchPoints * sizeof(packed_geometry::detail::Point);

    void stopCaching() {
        caching_ = false;
        cache_.release();
        std::vector<packed_geometry::detail::Point>{}.swap(points_);
        if (cacheCharged_ && charge_ && charge_->bytes() >= cacheBytes) charge_->shrink(charge_->bytes() - cacheBytes);
        cacheCharged_ = false;
        cacheRefused_ = false;
    }

    std::span<const packed_geometry::detail::Point> edge(sqlite3* db, sqlite3_int64 dataset, sqlite3_int64 ordinal,
                                                         std::size_t limit) {
        if (caching_) {
            if (const auto packed = cache_.find(dataset, ordinal)) {
                if (!packed_geometry::detail::line(*packed, points_, limit)) points_.clear();
                return points_;
            }
        }
        if (!edges_ || edgeDatabase_ != db) {
            edges_.reset();
            edges_.emplace(db, "SELECT record_kind, wkb_bytes, geometry FROM dataset_record "
                               "WHERE dataset_id = ?1 AND ordinal = ?2");
            edgeDatabase_ = db;
        }
        const auto& row = *edges_;
        // Leave the retained statement reset on every exit, without
        // replacing the error that ends the lookup.
        const struct Reset {
            const Statement& row;
            ~Reset() {
                sqlite3_reset(row.get());
                sqlite3_clear_bindings(row.get());
            }
        } reset{row};
        row.bind(1, dataset);
        row.bind(2, ordinal);
        if (!row.row() || recordKind(row.integer(0)) != RecordKind::spatial || row.null(1) || row.integer(1) <= 0)
            invalidModel();
        // A longer edge cannot belong to the line and is never decoded.
        const bool line = packed_geometry::detail::line(row.bytes(2), points_, limit);
        if (caching_ && !cacheRefused_) {
            if (!cacheCharged_) {
                cacheCharged_ = !charge_ || charge_->tryGrow(cacheBytes);
                cacheRefused_ = !cacheCharged_;
            }
            if (cacheCharged_) cache_.insert(dataset, ordinal, row.bytes(2));
        }
        if (!line) points_.clear();
        return points_;
    }

    ResourceManager* resources_;
    ResourceReservation* charge_;
    std::optional<ResourceReservation> decompression_;
    bool caching_{}, cacheCharged_{}, cacheRefused_{};
    EdgeCache cache_;
    feature_payload::Decompressor payloads_;
    std::optional<Statement> edges_;
    sqlite3* edgeDatabase_{};
    std::vector<packed_geometry::detail::Point> points_;
};

void decodeFields(ChartFeature& feature, View bytes, const ExtensionView& extensions, sqlite3_int64 workspace,
                  StoredForms& forms) {
    if (workspace < 0 || static_cast<std::uint64_t>(workspace) > feature_model_codec::maxDecodedBytes) invalidModel();
    ModelReader reader(forms.payload(bytes), &extensions, static_cast<std::size_t>(workspace));
    feature_model_codec::readFields(reader, feature);
    reader.finish();
}

std::string_view nameOf(const ChartFeature& feature) {
    for (const auto* attributes : {&feature.attributes, &feature.sourceAttributes}) {
        for (const auto& attribute : *attributes) {
            if (attribute.code != "OBJNAM" && attribute.code != "NOBJNM" &&
                attribute.code != "featureName" && attribute.code != "name" &&
                attribute.code != "featureName.name" && attribute.code != "featureName/name" &&
                !attribute.code.starts_with("featureName.name[")) continue;
            if (const auto* name = std::get_if<std::string>(&attribute.value()); name && !name->empty()) return *name;
            if (const auto* names = std::get_if<std::vector<std::string>>(&attribute.value());
                names && !names->empty()) return names->front();
        }
    }
    return {};
}

bool validExtent(const FeatureQueryExtent& extent) {
    return extent.west >= -180 && extent.west <= 180 && extent.east >= -180 && extent.east <= 180 &&
           extent.south >= -90 && extent.north <= 90 && extent.south <= extent.north;
}

std::optional<FeatureQueryExtent> extentOf(const ChartFeature& feature) {
    if (!feature.bounds) return std::nullopt;
    const auto& bounds = *feature.bounds;
    const FeatureQueryExtent extent{bounds.minX, bounds.minY, bounds.maxX, bounds.maxY};
    if (!validExtent(extent) || extent.west > extent.east) return std::nullopt;
    return extent;
}

FeatureSearchResult summary(const Statement& result) {
    FeatureSearchResult item{result.text(0), result.text(1), result.text(2), result.text(3), result.symbol(4),
        result.symbol(5), result.text(6), {}, result.text(11)};
    if (!result.null(7)) {
        FeatureQueryExtent extent{result.exact(7), result.exact(8), result.exact(9), result.exact(10)};
        if (validExtent(extent) && extent.west <= extent.east) item.extent = extent;
    }
    return item;
}

constexpr std::string_view summaries = "d.source, d.member, d.cell, f.source_id, f.type, f.source_type, f.name, "
                                       "f.west, f.south, f.east, f.north, d.fingerprint";
constexpr std::string_view features = " FROM dataset_record f JOIN dataset d ON d.id = f.dataset_id ";
// The owner's packed geometry for a boundary stored as runs of its rings.
constexpr std::string_view derivedOwner = "CASE WHEN f.wkb_bytes < 0 THEN (SELECT o.geometry FROM dataset_record o"
    " WHERE o.id = f.owner AND o.dataset_id = f.dataset_id AND o.ordinal = f.ordinal - 1) END";
constexpr std::string_view geometryById = R"sql(
    SELECT r.geometry, r.wkb_bytes, CASE WHEN r.wkb_bytes < 0 THEN p.geometry END, r.dataset_id, r.ordinal
    FROM dataset_record r LEFT JOIN dataset_record p
        ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
    WHERE r.id = ?1
)sql";

std::string phrase(std::string_view text) {
    std::string result{"\""};
    for (char character : text) {
        if (character == '"') result += '"';
        result += character;
    }
    return result + '"';
}

// Every stored box wider than 180 degrees spans Greenwich. Its geometry
// may wrap across the date line into the tile even if the box misses it.
// The second scan includes only these additional hits.
constexpr auto localBoxes = R"sql(
    SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= ?3 AND west <= ?4
    UNION ALL
    SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= 0 AND west <= 0
        AND east - west > 180 AND (east < ?3 OR west > ?4)
)sql";

// Parameters are numbered the same way across optional clauses. SQLite allows
// a numbered parameter to follow an unused position.
std::string matching(const FeatureSearch& query, std::string_view additionalJoin = {}, bool active = true,
                     bool wrappedGeometry = false) {
    // Navigation only. On wider or wrapped windows the second scan can
    // cost more than it saves. See tools/storage/spatial_probes.py.
    const bool local = active && wrappedGeometry && query.extent &&
        query.extent->west <= query.extent->east && query.extent->east <= query.extent->west + 0.02 + 1e-12;
    std::string result = local
        ? " FROM (" + std::string(localBoxes) + ") e CROSS JOIN dataset_record f ON f.id=e.id"
          " JOIN dataset d ON d.id=f.dataset_id "
        : std::string(features);
    result += additionalJoin;
    if (query.extent && !local) result += " JOIN feature_extent e ON e.id = f.id";
    if (!query.text.empty()) result += " JOIN feature_text t ON t.rowid = f.id";
    result += " WHERE f.name IS NOT NULL";
    // Evaluate visibility once per dataset. Unary + disqualifies the
    // dataset_id index here so a small viewport still starts at the R-tree.
    if (active) result += " AND +f.dataset_id IN (SELECT id FROM visible_dataset)";
    if (query.extent && !local) {
        result += " AND e.north >= ?1 AND e.south <= ?2";
        result += query.extent->west <= query.extent->east
            ? (wrappedGeometry ? " AND ((e.east >= ?3 AND e.west <= ?4) OR e.east - e.west > 180)"
                               : " AND e.east >= ?3 AND e.west <= ?4")
            : (wrappedGeometry ? " AND (e.east >= ?3 OR e.west <= ?4 OR e.east - e.west > 180)"
                               : " AND (e.east >= ?3 OR e.west <= ?4)");
    }
    if (!query.type.empty()) {
        // Repeat the partial-index predicate in each OR arm so SQLite
        // can use both class indexes for a type-only lookup.
        result += " AND ((f.type=?5 AND f.name IS NOT NULL) OR (f.source_type=?5 AND f.name IS NOT NULL))";
    }
    if (!query.text.empty()) result += " AND feature_text MATCH ?6";
    return result;
}

void bindQuery(const Statement& rows, const FeatureSearch& query) {
    if (query.extent) {
        rows.bind(1, query.extent->south);
        rows.bind(2, query.extent->north);
        rows.bind(3, query.extent->west);
        rows.bind(4, query.extent->east);
    }
    if (!query.type.empty()) rows.bindSymbol(5, query.type);
    if (!query.text.empty()) rows.bind(6, phrase(query.text));
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart feature operation canceled");
}

void indexText(const ChartFeature& record, std::string& text) {
    text.clear();
    appendAttributesJson(text, record.attributes);
    text += ' ';
    appendAttributesJson(text, record.sourceAttributes);
}

void hashPart(Xxh64& hash, const auto& part) {
    const std::uint64_t bytes = part.size();
    hash.add(&bytes, sizeof(bytes));
    if (bytes) hash.add(part.data(), bytes);
}

// Accumulate exactly the inputs needed to reconstruct the original FTS columns.
// Geometry and links do not participate. The dataset dictionary is hashed once.
void hashSearchRow(Xxh64& hash, sqlite3_int64 id, std::string_view type, std::string_view source,
                   std::string_view name, View payload, sqlite3_int64 workspace) {
    hash.add(&id, sizeof(id));
    hash.add(&workspace, sizeof(workspace));
    hashPart(hash, type);
    hashPart(hash, source);
    hashPart(hash, name);
    hashPart(hash, payload);
}

bool verifySearchRows(const Statement& rows, View extensions, sqlite3_int64 expected, std::stop_token stop) {
    Xxh64 hash;
    while (rows.row()) {
        checkStop(stop);
        try {
            hashSearchRow(hash, rows.integer(0), rows.symbolView(1), rows.symbolView(2), rows.literal(3),
                          rows.bytes(4), rows.integer(5));
        } catch (const std::runtime_error&) {
            return false;
        }
    }
    hashPart(hash, extensions);
    return std::bit_cast<sqlite3_int64>(hash.value()) == expected;
}

// The FTS5 delete command requires the exact original text. Verify each
// generation before issuing deletes. Both passes stream the ordinal index
// in the same write transaction, with no sort or retained field buffers.
// `forms` charges its decompressor once it meets a compressed payload.
void removeDatasets(sqlite3* db, StoredForms& forms, const std::string& selected,
                    std::initializer_list<std::string_view> keys, std::stop_token stop = {}) {
    const auto bind = [&](const Statement& statement) {
        int i = 0;
        for (auto key : keys) statement.bind(++i, key);
    };
    const auto project = [&](bool removing) {
        const Statement datasets(db, "SELECT id, extensions, search_digest FROM dataset" +
                                    (removing ? " WHERE id IN (" + selected + ')' : std::string{}));
        if (removing) bind(datasets);
        const Statement rows(db, R"sql(
            SELECT f.id, f.type, f.source_type, f.name, coalesce(f.payload,p.payload), f.workspace
            FROM dataset_record f LEFT JOIN dataset_record p
                ON p.id=f.owner AND p.dataset_id=f.dataset_id AND p.ordinal=f.ordinal-1
            WHERE f.dataset_id=?1 AND f.name IS NOT NULL ORDER BY f.ordinal
        )sql");
        const Statement change(db, removing
            ? "INSERT INTO feature_text(feature_text,rowid,type,source_type,name,attributes) "
              "VALUES ('delete', ?1, ?2, ?3, ?4, ?5)"
            : "INSERT INTO feature_text(rowid,type,source_type,name,attributes) VALUES (?1, ?2, ?3, ?4, ?5)");
        FeatureVocabulary vocabulary;
        while (datasets.row()) {
            checkStop(stop);
            const auto dictionary = datasets.bytes(1);
            rows.bind(1, datasets.integer(0));
            if (!verifySearchRows(rows, dictionary, datasets.integer(2), stop)) {
                if (removing) return false;
                invalidModel();
            }
            rows.reset();
            rows.bind(1, datasets.integer(0));
            const ExtensionView extensions(dictionary);
            while (rows.row()) {
                checkStop(stop);
                ChartFeature record;
                decodeFields(record, rows.bytes(4), extensions, rows.integer(5), forms);
                change.bind(1, rows.integer(0));
                change.bind(2, rows.symbolView(1));
                change.bind(3, rows.symbolView(2));
                change.bind(4, rows.literal(3));
                std::string text;
                indexText(record, text);
                change.bind(5, text);
                change.run();
            }
            rows.reset();
        }
        return true;
    };
    const bool complete = project(true);
    for (const auto& sql : {"DELETE FROM feature_extent WHERE id IN (SELECT id FROM dataset_record "
                            "WHERE name IS NOT NULL AND dataset_id IN (" + selected + "))",
                            "DELETE FROM dataset WHERE id IN (" + selected + ')'}) {
        const Statement remove(db, sql);
        bind(remove);
        remove.run();
    }
    if (!complete) {
        // Contentless FTS has no backing text for its own rebuild command.
        // Reconstruct every surviving document in the caller's transaction.
        checkStop(stop);
        execute(db, "INSERT INTO feature_text(feature_text) VALUES ('delete-all')");
        project(false);
    }
}

std::optional<std::uint64_t> generationOrder(sqlite3* db, std::string_view source, std::string_view member,
                                             std::string_view fingerprint, bool managedOnly = false) {
    const auto query = std::string(R"sql(
        SELECT d.record_order FROM dataset d
        WHERE d.source = ?1 AND d.member = ?2 AND d.fingerprint = ?3
    )sql") + (managedOnly ? " AND d.managed <> 0" : "");
    const Statement existing(db, query);
    existing.bind(1, source);
    existing.bind(2, member);
    existing.bind(3, fingerprint);
    if (!existing.row()) return std::nullopt;
    return std::bit_cast<std::uint64_t>(existing.integer(0));
}

// A slightly larger radius for the spherical index envelope covers the
// ellipsoid used by the azimuthal distance query. The final check uses metres.
FeatureQueryExtent searchExtent(double lon, double lat, double metres) {
    const auto radius = std::min(metres * 1.01 / earthRadiusMetres, std::numbers::pi);
    const auto south = std::max(-90.0, lat - radius / radians);
    const auto north = std::min(90.0, lat + radius / radians);
    if (south <= -90 || north >= 90) return {-180, south, 180, north};
    const auto longitude = std::asin(std::clamp(std::sin(radius) / std::cos(lat * radians), 0.0, 1.0)) / radians;
    return {std::remainder(lon - longitude, 360), south, std::remainder(lon + longitude, 360), north};
}

// Holding this row open keeps record and link reads in one SQLite snapshot.
class DatasetSnapshot {
public:
    DatasetSnapshot(sqlite3* db, ReadStatements& statements, std::string_view source, std::string_view member,
                    std::optional<std::string_view> fingerprint = {})
        : statements_(statements), row_(db, std::string(R"sql(
             SELECT d.id, d.fingerprint, d.standard, d.cell, d.edition, d.update_number, d.producer,
                 d.horizontal_crs, d.depth_units, d.elevation_units, d.depth_datum, d.elevation_datum,
                 d.compilation_scale, d.usage_band,
                 d.record_count, d.source_attributes, d.attribute_workspace, d.extensions FROM dataset d
        )sql") +
             (fingerprint ? "" : " JOIN visible_dataset v ON v.id = d.id") +
             " WHERE d.source = ?1 AND d.member = ?2 AND (?3 IS NULL OR d.fingerprint = ?3)", &statements),
          source_(source), member_(member) {
        row_.bind(1, source);
        row_.bind(2, member);
        if (fingerprint) row_.bind(3, *fingerprint);
        available_ = row_.row();
    }

    ReadStatements* statements() const { return &statements_; }
    bool available() const { return available_; }
    sqlite3_int64 id() const { return row_.integer(0); }
    std::optional<std::size_t> recordCount() const {
        if (!available_ || row_.null(14)) return std::nullopt;
        const auto count = row_.integer(14);
        if (count < 0 || static_cast<std::uint64_t>(count) > std::numeric_limits<std::size_t>::max()) invalidModel();
        return static_cast<std::size_t>(count);
    }
    const ExtensionView& extensions() const {
        if (!extensions_) extensions_.emplace(row_.bytes(17));
        return *extensions_;
    }
    std::size_t sourceAttributeBytes() const {
        const auto bytes = row_.integer(16);
        if (bytes < 0 || static_cast<std::uint64_t>(bytes) > feature_model_codec::maxDecodedBytes) invalidModel();
        return static_cast<std::size_t>(bytes);
    }
    DatasetMetadata metadata(bool includeSourceAttributes = true) const {
        const auto standard = row_.symbol(2);
        if (standard != "S-57" && standard != "S-101") invalidModel();
        DatasetMetadata metadata{standard == "S-101" ? EncStandard::s101 : EncStandard::s57,
            row_.text(3), row_.text(4), row_.text(5), row_.text(6), row_.symbol(7), row_.symbol(8), row_.symbol(9),
            row_.symbol(10), row_.symbol(11), asUnsigned(12), asUnsigned(13), {}};
        if (includeSourceAttributes && !row_.null(15)) {
            ModelReader reader(row_.bytes(15), &extensions(), sourceAttributeBytes());
            if (reader.byte() != feature_model_codec::modelVersion) invalidModel();
            metadata.sourceAttributes = reader.attributes();
            reader.finish();
        }
        return metadata;
    }
    StoredDatasetMetadata summary(bool includeSourceAttributes = true) const {
        return {{std::string(source_), std::string(member_), row_.text(1)}, metadata(includeSourceAttributes), recordCount()};
    }

private:
    unsigned asUnsigned(int column) const {
        const auto value = row_.integer(column);
        if (value < 0 || value > std::numeric_limits<unsigned>::max()) invalidModel();
        return static_cast<unsigned>(value);
    }

    ReadStatements& statements_;
    Statement row_;
    mutable std::optional<ExtensionView> extensions_;
    std::string_view source_;
    std::string_view member_;
    bool available_{};
};

constexpr std::string_view recordSelect = R"sql(
    SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
        coalesce(r.payload,p.payload), r.geometry, r.west, r.south, r.east, r.north,
        r.scale_minimum, r.scale_maximum, r.workspace, r.wkb_bytes, CASE WHEN r.wkb_bytes < 0 THEN p.geometry END,
        r.dataset_id
    FROM dataset_record r LEFT JOIN dataset_record p
        ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
    WHERE r.dataset_id = ?1
)sql";

ChartFeature readRecord(const Statement& row, const ExtensionView& extensions, StoredForms& forms,
                        bool attributes = true) {
    ChartFeature record;
    record.kind = recordKind(row.integer(1));
    record.sourceId = row.identifier(2);
    record.sourceType = row.name(3);
    record.type = row.name(4);
    record.conversion = row.symbolView(5);
    if (attributes) decodeFields(record, row.bytes(6), extensions, row.integer(14), forms);
    record.geometry = forms.geometry(row, 7, 15, 16, 17, 0);
    if (!row.null(8)) record.bounds = FeatureBounds{row.exact(8), row.exact(9), row.exact(10), row.exact(11)};
    record.scaleMinimum = row.exact(12);
    record.scaleMaximum = row.exact(13);
    return record;
}

FeatureLink readLink(const Statement& row) {
    return {recordKind(row.integer(2)), row.name(3), row.identifier(4), row.name(5), row.name(6)};
}

constexpr std::string_view linksSelect = R"sql(
    SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role
    FROM dataset_link WHERE dataset_id = ?1
)sql";

template <class Consume>
void replayRecords(sqlite3* db, const DatasetSnapshot& snapshot, std::size_t count, StoredForms& forms,
                   const Consume& consume, std::stop_token stop = {}, std::optional<RecordKind> kind = {},
                   std::span<const std::string_view> sourceTypes = {},
                   ChartRecordLinks associations = ChartRecordLinks::required, std::stop_token replayStop = {},
                   const ChartClassFilter& select = {}) {
    FeatureVocabulary vocabulary;
    const auto checkReplayStop = [&] {
        checkStop(stop);
        checkStop(replayStop);
    };
    checkReplayStop();
    std::string filter = kind ? " AND r.record_kind = ?2" : "";
    const int firstType = kind ? 3 : 2;
    if (!sourceTypes.empty()) {
        if (sourceTypes.size() > static_cast<std::size_t>(sqlite3_limit(db, SQLITE_LIMIT_VARIABLE_NUMBER, -1) - firstType + 1)) {
            throw std::invalid_argument("Too many source record types for feature replay");
        }
        filter += " AND r.source_type IN (";
        for (int i = 0; i < static_cast<int>(sourceTypes.size()); ++i) {
            if (i != 0) filter += ',';
            filter += '?' + std::to_string(firstType + i);
        }
        filter += ')';
    }
    const auto bind = [&](const Statement& statement) {
        statement.bind(1, snapshot.id());
        if (kind) statement.bind(2, static_cast<sqlite3_int64>(*kind));
        for (int i = 0; i < static_cast<int>(sourceTypes.size()); ++i) statement.bindSymbol(firstType + i, sourceTypes[i]);
    };
    std::size_t expected = count;
    if (!filter.empty()) {
        // Ordinals are unique in this generation. Their endpoints and total
        // still have to describe the complete sequence during filtered replay.
        const Statement cardinality(db, "SELECT count(*), count(CASE WHEN 1" + filter + R"sql( THEN 1 END),
                coalesce(min(ordinal), 0), coalesce(max(ordinal), -1)
            FROM dataset_record r WHERE dataset_id = ?1
        )sql");
        bind(cardinality);
        const auto total = static_cast<sqlite3_int64>(count);
        if (!cardinality.row() || cardinality.integer(0) != total || cardinality.integer(2) != 0 ||
            cardinality.integer(3) != total - 1) invalidModel();
        expected = static_cast<std::size_t>(cardinality.integer(1));
        checkReplayStop();
    }
    const Statement records(db, std::string(recordSelect) + filter + " ORDER BY r.ordinal");
    bind(records);
    std::optional<Statement> links;
    if (associations == ChartRecordLinks::required) {
        links.emplace(db, std::string(linksSelect) + (!filter.empty() ? R"sql(
            AND EXISTS (SELECT 1 FROM dataset_record r WHERE r.dataset_id = dataset_link.dataset_id
                        AND r.ordinal = dataset_link.record_ordinal
        )sql" + filter + ')' : "") + " ORDER BY record_ordinal, ordinal");
        bind(*links);
    }
    bool hasLink = links && links->row();
    const auto& extensions = snapshot.extensions();
    const StoredForms::EdgeScope edges(forms);
    sqlite3_int64 previousOrdinal = -1;
    std::size_t visited = 0;
    while (records.row()) {
        checkReplayStop();
        const auto recordOrdinal = records.integer(0);
        if (visited >= expected || recordOrdinal <= previousOrdinal ||
            static_cast<std::uint64_t>(recordOrdinal) >= count ||
            (filter.empty() && recordOrdinal != static_cast<sqlite3_int64>(visited))) invalidModel();
        const bool selected = !select || select(records.symbolView(3), records.symbolView(4));
        auto record = selected ? readRecord(records, extensions, forms) : ChartFeature{};
        sqlite3_int64 linkOrdinal{};
        while (hasLink && links->integer(0) == recordOrdinal) {
            checkReplayStop();
            if (links->integer(1) != linkOrdinal++) invalidModel();
            if (selected) record.links.push_back(readLink(*links));
            hasLink = links->row();
        }
        if (hasLink && links->integer(0) < recordOrdinal) invalidModel();
        if (selected) consume(std::move(record), static_cast<std::size_t>(recordOrdinal) + 1);
        previousOrdinal = recordOrdinal;
        ++visited;
    }
    checkReplayStop();
    if (visited != expected || hasLink) invalidModel();
}

std::optional<ChartDataset> loadDataset(sqlite3* db, const DatasetSnapshot& snapshot, StoredForms& forms) {
    const auto count = snapshot.recordCount();
    if (!count) return std::nullopt;
    ChartDataset dataset{snapshot.metadata(), {}};
    replayRecords(db, snapshot, *count, forms, [&](ChartFeature&& record, std::size_t) {
        dataset.features.push_back(std::move(record));
    });
    return dataset;
}

struct RecordLocator {
    LinkResolution resolution{LinkResolution::missing};
    sqlite3_int64 ordinal{};
    std::string sourceType;
};

class RecordLookup {
public:
    RecordLookup(sqlite3* db, const DatasetSnapshot& snapshot, StoredForms& forms)
        : extensions_(snapshot.extensions()), forms_(forms), datasetId_(snapshot.id()), key_(db, R"sql(
            SELECT ordinal, source_type FROM dataset_record
            WHERE dataset_id = ?1 AND record_kind = ?2 AND source_id = ?3 AND (?4 IS NULL OR source_type = ?4)
            LIMIT 2
          )sql", snapshot.statements()),
          record_(db, std::string(recordSelect) + " AND r.ordinal = ?2", snapshot.statements()),
          links_(db, std::string(linksSelect) + " AND record_ordinal = ?2 ORDER BY ordinal", snapshot.statements()) {}

    RecordLocator locate(RecordKind kind, std::string_view id, std::string_view type) const {
        key_.bind(1, datasetId_);
        key_.bind(2, static_cast<sqlite3_int64>(kind));
        key_.bindId(3, kind, id);
        if (!type.empty()) key_.bindSymbol(4, type);
        RecordLocator result;
        if (key_.row()) {
            result = {LinkResolution::resolved, key_.integer(0), key_.symbol(1)};
            if (key_.row()) result = {LinkResolution::ambiguous, 0, {}};
        }
        key_.reset();
        return result;
    }

    std::vector<FeatureLink> links(sqlite3_int64 ordinal) const {
        links_.bind(1, datasetId_);
        links_.bind(2, ordinal);
        std::vector<FeatureLink> result;
        while (links_.row()) {
            if (links_.integer(1) != static_cast<sqlite3_int64>(result.size())) invalidModel();
            result.push_back(readLink(links_));
        }
        links_.reset();
        return result;
    }

    ResolvedFeatureLink resolveLink(FeatureLink link) const {
        const auto found = locate(link.kind, link.targetId, link.targetLayer);
        std::optional<ChartRecordKey> target;
        if (found.resolution == LinkResolution::resolved) target = {link.kind, link.targetId, found.sourceType};
        return {std::move(link), found.resolution, std::move(target)};
    }

    std::vector<ResolvedFeatureLink> resolveLinks(sqlite3_int64 ordinal) const {
        auto outgoing = links(ordinal);
        std::vector<ResolvedFeatureLink> result;
        result.reserve(outgoing.size());
        for (auto& link : outgoing) result.push_back(resolveLink(std::move(link)));
        return result;
    }

    ChartFeature record(sqlite3_int64 ordinal, bool includeLinks = true) const {
        record_.bind(1, datasetId_);
        record_.bind(2, ordinal);
        if (!record_.row()) invalidModel();
        FeatureVocabulary vocabulary;
        auto result = readRecord(record_, extensions_, forms_);
        record_.reset();
        if (includeLinks) result.links = links(ordinal);
        return result;
    }

private:
    const ExtensionView& extensions_;
    StoredForms& forms_;
    sqlite3_int64 datasetId_;
    Statement key_;
    Statement record_;
    Statement links_;
};

// Only the portion of the projected geometry inside the search disk can
// affect a hit. Replace a run by its chord when all projected vertices
// lie in one convex ball disjoint from that disk. This preserves both
// distances inside the disk and ring winding there, including holes.
// Work on the disposable query copy, never the stored geometry.
class NearbyProjection {
    double lon_, lat_, radius_;

    bool local(double x, double y) const {
        return std::abs(x - lon_) <= 20 && std::abs(y - lat_) <= 20 && std::abs(y) <= 85;
    }

    // A conservative L1 radius in degrees around a vertex. On the local
    // patch, WGS84 length is >= 110 km per spherical degree. The longitude
    // bound follows from haversine with the smaller endpoint cosine and
    // sin(t)/t > 0.99 for t <= 10 degrees. Round down to 100 km.
    double reach(double x, double y) const {
        if (!local(x, y)) return 0;
        const double lower = 100000 * std::max(std::abs(y - lat_), std::abs(x - lon_) *
            std::cos(std::max(std::abs(y), std::abs(lat_)) * radians));
        // A meridian + parallel path is < 4500 km from the origin.
        // Azimuthal equidistant transverse scale is bounded by t/sin(t)
        // with t = distance / 6300 km, hence < 2. Coordinate travel costs
        // <= 112 km per degree. Leave a metre of numerical margin.
        return (lower - radius_ - 1) / 224000;
    }

    bool outside(const OGRGeometry& geometry) const {
        OGREnvelope b;
        geometry.getEnvelope(&b);
        if (!local(b.MinX, b.MinY) || !local(b.MaxX, b.MaxY)) return false;
        const auto limit = reach((b.MinX + b.MaxX) * .5, (b.MinY + b.MaxY) * .5);
        return (b.MaxX - b.MinX + b.MaxY - b.MinY) * .5 < limit;
    }

    void compact(OGRLineString& line) const {
        const int n = line.getNumPoints();
        if (n < 12) return;
        int output = 1;
        for (int i = 0; i < n - 1;) {
            const auto x = line.getX(i), y = line.getY(i);
            const double limit = reach(x, y);
            int end = i + 1;
            if (limit > 0) {
                int j = end;
                while (j < n && local(line.getX(j), line.getY(j)) &&
                       std::abs(line.getX(j) - x) + std::abs(line.getY(j) - y) < limit) ++j;
                end = std::max(end, j - 1);
            }
            // Leave enough coordinates for a closed linear ring.
            if (output < 3) end = std::min(end, n - 4 + output);
            if (output != end) line.setPoint(output, line.getX(end), line.getY(end));
            ++output;
            i = end;
        }
        if (output < n) line.setNumPoints(output);
    }

public:
    NearbyProjection(double lon, double lat, double radius) : lon_(lon), lat_(lat), radius_(radius) {}

    void compact(OGRGeometry& geometry) const {
        if (geometry.IsMeasured() || geometry.Is3D()) return;
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbLineString:
            compact(*geometry.toLineString());
            break;
        case wkbPolygon: {
            auto& polygon = *geometry.toPolygon();
            for (int i = polygon.getNumInteriorRings(); i > 0; --i) {
                auto& hole = *polygon.getInteriorRing(i - 1);
                if (outside(hole)) polygon.removeRing(i);
                else compact(hole);
            }
            if (auto* ring = polygon.getExteriorRing()) compact(*ring);
            break;
        }
        case wkbGeometryCollection:
        case wkbMultiPolygon:
        case wkbMultiLineString: {
            auto& collection = *geometry.toGeometryCollection();
            for (int i = collection.getNumGeometries() - 1; i >= 0; --i) {
                auto& part = *collection.getGeometryRef(i);
                if (outside(part)) collection.removeGeometry(i);
                else compact(part);
            }
            break;
        }
        default: break;
        }
    }
};

std::unique_ptr<OGRGeometry> readGeometry(std::span<const std::uint8_t> geometry) {
    if (geometry.empty()) return {};
    OGRGeometry* raw{};
    const auto error = OGRGeometryFactory::createFromWkb(geometry.data(), nullptr, &raw, geometry.size(), wkbVariantIso);
    if (error != OGRERR_NONE) return {};
    return std::unique_ptr<OGRGeometry>(raw);
}

std::unique_ptr<OGRGeometry> extentGeometry(FeatureQueryExtent extent) {
    if (extent.west == extent.east && extent.south == extent.north) {
        return std::make_unique<OGRPoint>(extent.west, extent.south);
    }
    if (extent.west == extent.east || extent.south == extent.north) {
        auto line = std::make_unique<OGRLineString>();
        line->addPoint(extent.west, extent.south);
        line->addPoint(extent.east, extent.north);
        return line;
    }
    OGRLinearRing ring;
    ring.addPoint(extent.west, extent.south);
    ring.addPoint(extent.east, extent.south);
    ring.addPoint(extent.east, extent.north);
    ring.addPoint(extent.west, extent.north);
    ring.closeRings();
    auto polygon = std::make_unique<OGRPolygon>();
    if (polygon->addRing(&ring) != OGRERR_NONE) throw std::runtime_error("Cannot construct feature search extent");
    return polygon;
}

class GeometryExtent {
public:
    enum class Longitude { wrapped, continuous };

    explicit GeometryExtent(FeatureQueryExtent extent, Longitude longitude = Longitude::wrapped) {
        if (!OGRGeometryFactory::haveGEOS()) throw std::runtime_error("Exact spatial queries require GDAL with GEOS");
        if (longitude == Longitude::continuous) {
            if (extent.west > extent.east) extent.east += 360;
            longitudeReference_ = std::midpoint(extent.west, extent.east);
            first_ = extentGeometry(extent);
            second_ = extentGeometry({extent.west - 360, extent.south, extent.east - 360, extent.north});
            third_ = extentGeometry({extent.west + 360, extent.south, extent.east + 360, extent.north});
            return;
        }
        if (extent.west <= extent.east) {
            first_ = extentGeometry(extent);
        } else {
            first_ = extentGeometry({extent.west, extent.south, 180, extent.north});
            second_ = extentGeometry({-180, extent.south, extent.east, extent.north});
        }
        wrapOptions_.SetNameValue("WRAPDATELINE", "YES");
    }

    std::optional<bool> intersects(std::span<const std::uint8_t> geometry) {
        auto candidate = readGeometry(geometry);
        if (!candidate) return std::nullopt;
        if (candidate->IsEmpty()) return false;
        if (candidate->hasCurveGeometry()) {
            candidate.reset(candidate->getLinearGeometry());
            if (!candidate) return std::nullopt;
        }
        if (longitudeReference_) {
            // Match the partition's shortest-edge unwrapping and adjacent world copies.
            const auto aligned = unwrapSpatialGeometry(*candidate, *longitudeReference_);
            if (!aligned) return std::nullopt;
            return first_->Intersects(aligned.get()) || second_->Intersects(aligned.get()) ||
                third_->Intersects(aligned.get());
        }
        OGREnvelope bounds;
        candidate->getEnvelope(&bounds);
        if (bounds.MinX < -170 && bounds.MaxX > 170) {
            auto wrapped = std::unique_ptr<OGRGeometry>(
                OGRGeometryFactory::transformWithOptions(candidate.get(), nullptr, wrapOptions_.List(), wrapCache_));
            if (wrapped) candidate = std::move(wrapped);
        }
        return first_->Intersects(candidate.get()) || (second_ && second_->Intersects(candidate.get()));
    }

private:
    std::optional<double> longitudeReference_;
    std::unique_ptr<OGRGeometry> first_;
    std::unique_ptr<OGRGeometry> second_;
    std::unique_ptr<OGRGeometry> third_;
    CPLStringList wrapOptions_;
    OGRGeometryFactory::TransformWithOptionsCache wrapCache_;
};

// One queue per managed feature connection. Callers keep source leases and
// reservations through completion. A task never waits for a chart-pool job.
class FeatureWriter {
    using Task = std::packaged_task<FeatureStore::StageResult()>;
    struct Job { Priority priority; Task task; };
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<Job> queue_;
    bool closing_{};
    // Runs on the writer thread once no task arrived for a short while.
    // A shared transaction can stay open across consecutive tasks until then.
    std::function<void()> idle_;
    std::thread thread_{[this] {
        bool settled = true;
        for (;;) {
            std::unique_lock lock(mutex_);
            const auto ready = [&] { return closing_ || !queue_.empty(); };
            if (settled) {
                changed_.wait(lock, ready);
            } else if (!changed_.wait_for(lock, lingerTime, ready)) {
                lock.unlock();
                idle_();
                settled = true;
                continue;
            }
            if (queue_.empty()) {
                lock.unlock();
                if (!settled) idle_();
                return;
            }
            auto job = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();
            changed_.notify_all();
            job.task();
            settled = !idle_;
        }
    }};

public:
    static constexpr std::chrono::milliseconds lingerTime{200};
    explicit FeatureWriter(std::function<void()> idle = {}) : idle_(std::move(idle)) {}
    ~FeatureWriter() {
        {
            std::lock_guard lock(mutex_);
            closing_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }

    FeatureStore::StageResult submit(Task task, std::stop_token stop, const FeatureStore::WhileQueued& work) {
        const auto priority = currentJobPriority();
        auto done = task.get_future();
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, stop, [&] { return queue_.size() < 64; });
            checkStop(stop);
            const auto at = std::ranges::find_if(queue_, [&](const Job& job) { return job.priority > priority; });
            queue_.insert(at, Job{priority, std::move(task)});
        }
        changed_.notify_all();
        // The task borrows the producer's encoded rows. Even failed
        // portrayal must keep them alive until the last SQLite step.
        try {
            if (work) work();
        } catch (...) {
            done.wait();
            throw;
        }
        return done.get();
    }
};

struct EncodedRow {
    ChartFeature header;
    Bytes payload;
    std::string name, text;
    std::optional<FeatureQueryExtent> extent;
    std::size_t workspace{};
    std::int64_t wkbBytes{};
    bool searchable{}, shared{};
};

// The stored forms a store's schema admits. Compression and edge references
// also need the encoder's heap, so a writer can leave them out of one cell.
struct StoreForms {
    bool deriveBoundaries{}, packCollections{}, compress{};
};

// Callback views are only valid until the next replay step. Copy the compact
// representation for queued writes. Streaming writes borrow the same views.
struct RecordEncoder {
    struct Overflow {};
    Extensions extensions;
    ModelWriter metadata{&extensions}, payload{&extensions};
    serde::Writer packed{packed_geometry::maxBytes}, derived{packed_geometry::maxBytes};
    serde::Writer referenced{packed_geometry::maxBytes}, check{packed_geometry::maxBytes};
    feature_payload::Compressor compressor;
    packed_geometry::EdgeIndex edges;
    Xxh64 order;
    Bytes previous, previousStored, owner;
    std::string text;
    std::int64_t ordinal{};
    bool parent{}, ownerPacked{};
    StoreForms forms;

    // Edge verification buffers keep at most this much between records.
    // Matching a feature with at most this much WKB stays within them and
    // the edge index's point scratch.
    static constexpr std::size_t referenceScratchBytes = 64U << 10;
    // Reserves the heap of matching edges for a larger feature, until its
    // row is written. A refused feature keeps its packed coordinates. Unset,
    // matching is not accounted.
    std::function<std::optional<ResourceReservation>(std::size_t)> reserveReference;

    // Matching holds the points of a line twice, at 16 bytes each, and two
    // buffers of the packed size, which is smaller than the WKB.
    static std::size_t referenceBytes(std::size_t wkb, std::size_t packed) { return 2 * wkb + 2 * packed; }

    // The heap of a streaming encoder beyond its scratch writers.
    static std::size_t streamingBytes() {
        return feature_payload::Compressor::maxHeapBytes() + feature_payload::sharedCompressionBytes() +
               packed_geometry::EdgeIndex::maxHeapBytes() + 2 * referenceScratchBytes;
    }

    RecordEncoder(const DatasetMetadata& meta, StoreForms admitted) : forms(admitted) {
        metadata.byte(feature_model_codec::modelVersion);
        metadata.attributes(meta.sourceAttributes);
    }

    // The heap of the compressor and the edge index.
    std::size_t formBytes() const { return compressor.bytes() + edges.bytes(); }

    void encode(const ChartFeature& record, const auto& consume, bool bounded = false) {
        const auto workspace = fieldWorkspace(record.sourceAttributes) + fieldWorkspace(record.attributes);
        if (bounded && workspace > (128U << 10)) {
            throw Overflow{};
        }
        payload.clear();
        feature_model_codec::writeFields(payload, record);
        order.add(&record.kind, sizeof(record.kind));
        hashPart(order, record.sourceType.text());
        hashPart(order, record.sourceId);
        hashPart(order, record.type.text());
        hashPart(order, std::string_view(record.conversion));
        hashPart(order, record.geometry);
        hashPart(order, payload.data());
        order.add(&record.scaleMinimum, sizeof(record.scaleMinimum));
        order.add(&record.scaleMaximum, sizeof(record.scaleMaximum));
        const std::uint64_t links = record.links.size();
        order.add(&links, sizeof(links));
        for (const auto& link : record.links) {
            order.add(&link.kind, sizeof(link.kind));
            hashPart(order, link.targetLayer.text());
            hashPart(order, link.targetId);
            hashPart(order, link.association.text());
            hashPart(order, link.role.text());
        }
        const bool edge = record.sourceType == "osea:boundary";
        const bool searchable = record.kind == RecordKind::feature && (!edge || record.type == "Coastline");
        const bool shared = edge && parent && previous == payload.data();
        const auto compressed = packed_geometry::pack(record.geometry, packed, forms.packCollections);
        // Held until the referenced row is written and its buffers trimmed.
        std::optional<ResourceReservation> matching;
        const Bytes* stored = compressed ? &packed.data() : &record.geometry;
        auto wkb = compressed ? static_cast<std::int64_t>(record.geometry.size()) : 0;
        // A shared boundary row points at its owner, so readers can restore
        // its packed coordinates from the owner's. The record order digest
        // still covers the original WKB.
        if (forms.deriveBoundaries && shared && compressed && ownerPacked &&
            packed_geometry::derive(packed.data(), owner, derived)) {
            stored = &derived.data();
            wkb = -wkb;
        } else if (forms.compress && compressed) {
            // S-57 cells list their spatial records before the features
            // assembled from them.
            if (record.kind == RecordKind::spatial) edges.add(ordinal, packed.data());
            else if (record.kind == RecordKind::feature && admitReference(record.geometry.size(), matching) &&
                     edges.reference(packed.data(), ordinal, referenced, check))
                stored = &referenced.data();
            if (check.data().capacity() > referenceScratchBytes) check = serde::Writer(packed_geometry::maxBytes);
        }
        // A shared row stores no payload. Its search digest covers the
        // owner's stored payload, which readers use in its place.
        const auto dictionary = feature_payload::dictionaryFor(record.sourceType.text());
        const View storedPayload = shared ? View(previousStored)
            : forms.compress ? compressor.store(payload.data(), dictionary)
                             : View(payload.data());
        parent = !edge && record.sourceType.starts_with("osea:") && payload.data().size() <= 64 * 1024;
        if (parent) {
            previous = payload.data();
            previousStored.assign(storedPayload.begin(), storedPayload.end());
        }
        // Readers derive a boundary from the owner's stored packed geometry.
        ownerPacked = forms.deriveBoundaries && parent && compressed && stored == &packed.data() &&
            packed.data().size() <= packed_geometry::maxOwnerBytes;
        if (ownerPacked) owner = packed.data();
        const auto name = searchable ? nameOf(record) : std::string_view{};
        if (searchable) indexText(record, text);
        else text.clear();
        const auto extent = searchable ? extentOf(record) : std::nullopt;
        consume(record, storedPayload, *stored, wkb, workspace, searchable, shared, name, text, extent);
        if (text.capacity() > 64 * 1024) std::string{}.swap(text);
        if (referenced.data().capacity() > referenceScratchBytes) referenced = serde::Writer(packed_geometry::maxBytes);
        ++ordinal;
    }

private:
    bool admitReference(std::size_t wkb, std::optional<ResourceReservation>& matching) const {
        if (wkb <= referenceScratchBytes || !reserveReference) return true;
        matching = reserveReference(referenceBytes(wkb, packed.data().size()));
        return matching.has_value();
    }
};

struct EncodedCell {
    static constexpr std::size_t budget = encodedCellBytes;
    using Overflow = RecordEncoder::Overflow;
    static const DatasetMetadata& checked(const DatasetMetadata& meta) {
        if (fieldWorkspace(meta.sourceAttributes) > budget) throw Overflow{};
        return meta;
    }
    RecordEncoder encoder;
    std::deque<EncodedRow> rows;
    EncodedCell(const ChartRecordSource& source, std::stop_token stop, ResourceReservation* reservation,
                StoreForms forms)
        : encoder(checked(source.metadata), forms) {
        // Leave room for the bounded extension dictionary and scratch.
        std::size_t remaining = budget - (256U << 10);
        if (encoder.metadata.data().capacity() > remaining) throw Overflow{};
        remaining -= encoder.metadata.data().capacity();
        // The compressor uses dictionaries shared by the process.
        if (forms.compress) {
            const auto shared = feature_payload::sharedCompressionBytes();
            if (shared > remaining) throw Overflow{};
            remaining -= shared;
        }
        std::size_t formBytes = 0, packing = 0;
        // Matching edges for a large feature grows the cell's reservation
        // beyond its packing in the same way.
        if (reservation && forms.compress) {
            encoder.reserveReference = [&](std::size_t bytes) -> std::optional<ResourceReservation> {
                const auto required = budget + packing + bytes;
                if (required > reservation->bytes() && !reservation->tryGrow(required - reservation->bytes()))
                    return std::nullopt;
                return ResourceReservation{};
            };
        }
        source.replay([&](const ChartFeature& record) {
            checkStop(stop);
            // Dense coastlines often compress to a small row. Account for
            // vector growth during packing separately from the queued rows.
            // Deriving the next boundary needs about twice this record's WKB
            // size if it is the owner, which the same growth covers.
            const auto size = record.geometry.size();
            if (size > packed_geometry::maxBytes) throw Overflow{};
            packing = reservation && size > (64U << 10) ? 2 * std::bit_ceil(size) : 0;
            if (packing) {
                const auto required = budget + packing;
                if (required > reservation->bytes() && !reservation->tryGrow(required - reservation->bytes())) {
                    throw Overflow{};
                }
            }
            encoder.encode(record, [&](const ChartFeature& r, View payload, const Bytes& geometry,
                                       std::int64_t wkb, std::size_t workspace, bool searchable, bool shared,
                                       std::string_view name, const std::string& text, const auto& extent) {
                auto bytes = sizeof(EncodedRow) + 128 + r.sourceId.size() + r.type.size() + r.sourceType.size() +
                    std::string_view(r.conversion).size() + payload.size() + geometry.size() + name.size() + text.size();
                for (const auto& link : r.links)
                    bytes += sizeof(FeatureLink) + link.targetId.size() + link.targetLayer.size() +
                             link.association.size() + link.role.size();
                // The compression context and edge index grow with the cell.
                const auto heap = encoder.formBytes();
                if (heap > formBytes) bytes += heap - formBytes;
                formBytes = std::max(formBytes, heap);
                if (bytes > remaining) throw Overflow{};
                remaining -= bytes;
                auto& row = rows.emplace_back();
                auto& h = row.header;
                h.kind = r.kind;
                h.sourceId = r.sourceId;
                h.type = r.type;
                h.sourceType = r.sourceType;
                h.conversion = r.conversion;
                h.links = r.links;
                h.bounds = r.bounds;
                h.scaleMinimum = r.scaleMinimum;
                h.scaleMaximum = r.scaleMaximum;
                h.geometry = geometry;
                row.payload.assign(payload.begin(), payload.end());
                row.name = name;
                row.text = text;
                row.extent = extent;
                row.workspace = workspace;
                row.wkbBytes = wkb;
                row.searchable = searchable;
                row.shared = shared;
            }, true);
        });
        encoder.reserveReference = nullptr;
        // Only the dictionary, metadata and order hash are needed by persist.
        encoder.payload = ModelWriter(&encoder.extensions);
        encoder.packed = serde::Writer(packed_geometry::maxBytes);
        encoder.derived = serde::Writer(packed_geometry::maxBytes);
        encoder.referenced = serde::Writer(packed_geometry::maxBytes);
        encoder.check = serde::Writer(packed_geometry::maxBytes);
        encoder.edges.clear();
        encoder.compressor.release();
        Bytes{}.swap(encoder.previous);
        Bytes{}.swap(encoder.previousStored);
        Bytes{}.swap(encoder.owner);
        std::string{}.swap(encoder.text);
        if (reservation) reservation->shrink(budget);
    }
};

} // namespace

// All shards of one store share this gate. Acquire after the shard mutex
// so waiting for a busy shard never consumes another shard's slot.
namespace {
using WriterGate = std::counting_semaphore<8>;
struct WriterSlot {
    WriterGate* gate;
    bool profile;
    WriterSlot(WriterGate* limit, bool measure) : gate(limit), profile(measure) {
        if (gate) {
            prep::Timer timer(prep::writerWait);
            gate->acquire();
        }
        if (profile) {
            const auto running = ++prep::active;
            auto peak = prep::peak.load();
            while (peak < running && !prep::peak.compare_exchange_weak(peak, running)) {}
        }
    }
    ~WriterSlot() {
        if (profile) --prep::active;
        if (gate) gate->release();
    }
};
} // namespace

struct FeatureStore::Impl {
    std::shared_ptr<WriterGate> gate;
    const std::uint64_t connectionId = [] {
        static std::atomic<std::uint64_t> next{};
        return ++next;
    }();
    std::shared_ptr<ResourceManager> resources;
    std::size_t pageCacheKiB;
    ResourceReservation pageCache, inventoryCache;
    sqlite::Connection database{nullptr, sqlite3_close};
    mutable ReadStatements statements;
    // After `database`, so its statement is finalized first.
    mutable StoredForms forms{resources.get(), &pageCache};
    mutable std::mutex mutex;
    std::filesystem::path inventoryPath;
    bool attached{};
    bool initialImport{};
    StoreForms admitted;
    // While deferred, commits skip the WAL sync and cells queued on the writer
    // can share one transaction. Each cell writes inside its own savepoint.
    bool deferred{}, shared{};
    sqlite3_int64 autocheckpoint{};
    std::chrono::steady_clock::time_point sharedSince;
    std::exception_ptr sharedFailure;
    std::unique_ptr<FeatureWriter> writer;
    bool profile{};
    std::atomic_uint64_t encoded{}, streamed{}, encodeNs{}, queueNs{}, writeNs{}, spatialNs{}, textNs{}, commitNs{};

    ~Impl() {
        if (profile && (encoded || streamed)) {
            std::osyncstream(std::clog) << "Feature writer | " << encoded << " encoded, " << streamed
                << " streamed | summed ms encoding " << encodeNs / 1000000 << " queue/lock " << queueNs / 1000000
                << " SQL and streaming " << writeNs / 1000000 << " including R-tree " << spatialNs / 1000000
                << " FTS " << textNs / 1000000 << " | commit " << commitNs / 1000000 << '\n';
        }
    }

    Impl(const std::filesystem::path& path, Mode mode, const Options& options, bool exactVersionsOnly = false,
         sqlite3_int64 created = schemaVersion)
        : resources(options.resources), pageCacheKiB(options.pageCacheKiB) {
        // Include a frozen dictionary, retained lookup programs, the writer's
        // bounded extension map and its one previous OSea attribute stream.
        const auto overhead = ReadStatements::limit + Extensions::capacity +
            (mode == Mode::readOnly ? 0 : 192 * 1024);
        if (options.pageCacheKiB == 0 || options.pageCacheKiB > std::numeric_limits<int>::max() ||
            options.pageCacheKiB > (std::numeric_limits<std::size_t>::max() - overhead) / 1024) {
            throw std::invalid_argument("SQLite page cache must be a positive number of KiB");
        }
        if (resources) {
            auto charge = resources->tryReserve(ResourceKind::featureIndex, options.pageCacheKiB * 1024 + overhead);
            if (!charge) throw ResourcePressure("Chart feature SQLite page cache");
            pageCache = std::move(*charge);
        }
        if (mode == Mode::readWrite && path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path());
        }
        const int flags = mode == Mode::readOnly ? SQLITE_OPEN_READONLY :
            SQLITE_OPEN_READWRITE | (mode == Mode::readWrite ? SQLITE_OPEN_CREATE : 0);
        // Public operations serialize this connection with mutex. Record replays
        // open an independent connection owned by their calling thread.
        database = sqlite::open(chart::platform::narrow(path).c_str(), flags | SQLITE_OPEN_NOMUTEX, "Open chart feature database " + path.string());
        auto* handle = database.get();
        sqlite3_busy_timeout(handle, 2000);
        if (!options.inventory.empty() && mode == Mode::readWrite) {
            reserveInventoryCache();
        }
        initialize(handle, mode, options.inventory.empty() ? options.inventory : std::filesystem::canonical(options.inventory),
                   options.shards, created);
        execute(handle, ("PRAGMA cache_size = -" + std::to_string(options.pageCacheKiB)).c_str());
        const auto version = scalar(handle, "PRAGMA user_version");
        admitted = {version >= boundarySchemaVersion, version == schemaVersion, version == schemaVersion};
        // During bulk imports many cells update the same R-tree and FTS
        // pages. Let one checkpoint cover more versions of these hot pages.
        // The WAL remains FULL synchronous at every transaction commit.
        if (mode == Mode::readWrite && options.pageCacheKiB >= 16 * 1024) {
            // At the default 4 KiB page size allow up to 256 MiB between
            // checkpoints. Reuse the WAL, without expanding the pager cache.
            execute(handle, "PRAGMA wal_autocheckpoint = 65536");
        }
        execute(handle, "PRAGMA temp_store = FILE");
        if (exactVersionsOnly) return;
        if (!loadBinding()) setDatasetView(handle, false);
        else attachInventory();
        profile = options.profile;
        if (options.parallelEncoding && mode == Mode::readWrite)
            writer = std::make_unique<FeatureWriter>([this] { settle(); });
    }

    // Requires mutex. Earlier cells already reported success, so a failed
    // shared commit is also kept for commitDeferred().
    void commitShared() {
        if (!shared) return;
        shared = false;
        try {
            if (sqlite3_get_autocommit(database.get()))
                throw std::runtime_error("Shared chart feature transaction rolled back");
            execute(database.get(), "COMMIT");
        } catch (...) {
            sqlite3_exec(database.get(), "ROLLBACK", nullptr, nullptr, nullptr);
            if (!sharedFailure) sharedFailure = std::current_exception();
            throw;
        }
    }

    void settle() noexcept {
        const std::lock_guard lock(mutex);
        try {
            commitShared();
        } catch (...) {
        }
    }

    void reserveInventoryCache() {
        if (resources && !inventoryCache.bytes()) {
            auto charge = resources->tryReserve(ResourceKind::featureIndex, 256 * 1024);
            if (!charge) throw ResourcePressure("Attached generation inventory SQLite page cache");
            inventoryCache = std::move(*charge);
        }
    }

    bool loadBinding() {
        const auto binding = readBinding(database.get());
        if (!binding) return false;
        inventoryPath = *binding;
        return true;
    }

    void attachInventory() {
        reserveInventoryCache();
        auto* db = database.get();
        if (!std::filesystem::is_regular_file(inventoryPath)) {
            throw std::runtime_error("Chart generation inventory is unavailable: " + inventoryPath.string());
        }
        const Statement attach(db, "ATTACH DATABASE ?1 AS generation_inventory");
        attach.bind(1, platform::utf8(inventoryPath));
        attach.run();
        checkInventoryVersion(db, "PRAGMA generation_inventory.user_version");
        execute(db, "PRAGMA generation_inventory.cache_size=-256");
        setDatasetView(db, true);
        attached = true;
    }

    FeatureStore::Revision revision() const {
        auto* db = database.get();
        return {scalar(db, "PRAGMA main.data_version"),
            attached ? scalar(db, "PRAGMA generation_inventory.data_version") : -1,
            sqlite3_total_changes64(db)};
    }

    // Keep the feature snapshot that established that there was no binding.
    // Otherwise a writer could bind and stage rows between this check and
    // the lookup through the standalone view.
    ActiveRead beginVisibleRead(std::stop_token stop = {}) {
        auto* db = database.get();
        ActiveRead read(db, attached, stop);
        if (attached || stop.stop_requested()) return read;
        if (!loadBinding()) return read;
        read.close();
        attachInventory();
        return ActiveRead(db, true, stop);
    }

};

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode)
    : FeatureStore(database, mode, Options{}) {}

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode, Options options)
    : FeatureStore(database, mode, std::move(options), 0) {}

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode, Options options, std::int64_t created) {
    if (!options.shards || options.shards > 8) throw std::invalid_argument("Invalid feature shard count");
    auto root = options;
    if (options.shards > 1 && !std::filesystem::exists(database)) {
        root.pageCacheKiB = std::min<std::size_t>(128, options.pageCacheKiB);
        root.parallelEncoding = false;
    }
    impl_ = std::make_unique<Impl>(database, mode, root, false, created ? created : schemaVersion);
    auto* db = impl_->database.get();
    if (!scalar(db, "SELECT EXISTS(SELECT 1 FROM sqlite_schema WHERE name='feature_layout')")) return;
    const auto count = scalar(db, "SELECT count FROM feature_layout");
    if (count < 2 || count > 8) throw std::runtime_error("Invalid feature layout");
    if (mode == Mode::readWrite && !options.regions.empty()) {
        Transaction lock(db, false);
        execute(db, "UPDATE main.feature_layout SET count=count WHERE 0");
        std::vector<double> load(count);
        const Statement existing(db, "SELECT shard,sum(weight) FROM feature_route GROUP BY shard");
        while (existing.row()) load.at(existing.integer(0)) = existing.integer(1);
        std::vector<FeatureRegion> pending;
        std::unordered_set<std::string> seen;
        const Statement known(db, "SELECT 1 FROM feature_route WHERE cell=?1");
        for (const auto& c : options.regions) {
            if (!seen.insert(c.key).second) continue;
            known.bind(1, c.key);
            if (!known.row()) pending.push_back(c);
            known.reset();
        }
        const Statement insert(db, "INSERT INTO feature_route VALUES(?1,?2,?3)");
        partitionFeatures(std::move(pending), std::move(load), [&](const auto& c, unsigned shard) {
            insert.bind(1, c.key);
            insert.bind(2, static_cast<sqlite3_int64>(shard));
            insert.bind(3, static_cast<sqlite3_int64>(c.weight));
            insert.run();
        });
        lock.commit();
    }
    impl_->writer.reset();
    execute(db, "PRAGMA cache_size=-128");
    if (impl_->pageCacheKiB > 128 && impl_->pageCache.bytes()) {
        impl_->pageCache.shrink(impl_->pageCache.bytes() - (impl_->pageCacheKiB - 128) * 1024);
    }
    options.pageCacheKiB = std::max<std::size_t>(1, options.pageCacheKiB / count);
    if (options.writerLimit && options.writerLimit < static_cast<unsigned>(count))
        impl_->gate = std::make_shared<WriterGate>(options.writerLimit);
    options.shards = 1;
    options.regions = {};
    // A shard created to complete an interrupted layout takes the root's
    // schema, so the release that created the root can still open it.
    const auto version = scalar(db, "PRAGMA user_version");
    for (int i = 0; i < count; ++i) {
        auto path = database;
        path += ".part-" + std::to_string(i) + ".sqlite";
        shards_.push_back(std::unique_ptr<FeatureStore>(new FeatureStore(path, mode, options, version)));
        shards_.back()->impl_->gate = impl_->gate;
    }
}

// The directory has one immutable row per chart name, independent of edition,
// archive, worker count and the architecture reopening the cache.
FeatureStore& FeatureStore::route(std::string_view source, std::string_view member, bool writing) const {
    auto key = member.empty() ? source : member;
    key.remove_prefix(key.find_last_of("/\\") + 1);
    key = key.substr(0, key.find_last_of('.'));
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    Xxh64 hash;
    hash.add(key.data(), key.size());
    const auto fallback = hash.value() % shards_.size();
    const auto find = [&]() -> std::optional<std::size_t> {
        const Statement row(db, "SELECT shard FROM feature_route WHERE cell=?1", &impl_->statements);
        row.bind(1, key);
        if (row.row()) return row.integer(0);
        return {};
    };
    if (const auto id = find()) return *shards_.at(*id);
    if (!writing) return *shards_[fallback];
    // Pin cells with no catalogue geometry before staging, even when another
    // process is adding a regional plan concurrently.
    const Statement insert(db, "INSERT OR IGNORE INTO feature_route VALUES(?1,?2,1)");
    insert.bind(1, key);
    insert.bind(2, static_cast<sqlite3_int64>(fallback));
    insert.run();
    return *shards_.at(find().value());
}

FeatureStore::~FeatureStore() = default;

bool FeatureStore::contains(std::string_view source, std::string_view member, std::string_view fingerprint) const {
    if (!shards_.empty()) return route(source, member).contains(source, member, fingerprint);
    const std::lock_guard lock(impl_->mutex);
    return generationOrder(impl_->database.get(), source, member, fingerprint).has_value();
}

bool FeatureStore::containsManaged(const DatasetVersionRef& version) const {
    return managedRecordOrder(version).has_value();
}

std::optional<std::uint64_t> FeatureStore::managedRecordOrder(const DatasetVersionRef& version) const {
    if (!shards_.empty()) return route(version.source, version.member).managedRecordOrder(version);
    const std::lock_guard lock(impl_->mutex);
    return generationOrder(impl_->database.get(), version.source, version.member, version.fingerprint, true);
}

std::vector<std::uint64_t> FeatureStore::managedRecordOrders(std::string_view fingerprint) const {
    if (!shards_.empty()) {
        std::vector<std::uint64_t> all;
        for (const auto& shard : shards_) {
            const auto orders = shard->managedRecordOrders(fingerprint);
            all.insert(all.end(), orders.begin(), orders.end());
        }
        return all;
    }
    const std::lock_guard lock(impl_->mutex);
    const Statement rows(impl_->database.get(), "SELECT record_order FROM dataset WHERE fingerprint=?1 AND managed<>0");
    rows.bind(1, fingerprint);
    std::vector<std::uint64_t> orders;
    while (rows.row()) orders.push_back(std::bit_cast<std::uint64_t>(rows.integer(0)));
    return orders;
}

void FeatureStore::replace(std::string_view source, std::string_view member, std::string_view fingerprint,
                           const ChartDataset& dataset, std::stop_token stop) {
    write({std::string(source), std::string(member), std::string(fingerprint)}, chartRecords(dataset), false, stop);
}

void FeatureStore::bindInventory(const std::filesystem::path& inventory) {
    for (auto& shard : shards_) shard->bindInventory(inventory);
    const std::lock_guard lock(impl_->mutex);
    const auto path = std::filesystem::canonical(inventory);
    if (impl_->attached) {
        if (!sameFile(impl_->inventoryPath, path)) {
            throw std::runtime_error("Chart feature database already belongs to a different generation inventory");
        }
        return;
    }
    checkInventoryFile(path);
    auto* db = impl_->database.get();
    {
        Transaction transaction(db);
        if (const auto binding = readBinding(db)) {
            if (!sameFile(*binding, path)) throw std::runtime_error("Chart feature inventory changed");
        } else {
            const Statement bind(db, "INSERT INTO generation_inventory_path VALUES (?1)");
            bind.bind(1, inventoryBinding(db, path));
            bind.run();
        }
        transaction.commit();
    }
    impl_->inventoryPath = path;
    impl_->attachInventory();
}

void FeatureStore::stage(const DatasetVersionRef& version, const ChartDataset& dataset, std::stop_token stop) {
    stage(version, chartRecords(dataset), stop);
}

FeatureStore::StageResult FeatureStore::stage(const DatasetVersionRef& version, const ChartRecordSource& source,
                                             std::stop_token stop, const WhileQueued& work) {
    return write(version, source, true, stop, false, work);
}

bool FeatureStore::beginInitialImport() {
    if (!shards_.empty()) {
        try {
            for (auto& shard : shards_) {
                if (shard->beginInitialImport()) continue;
                endInitialImport();
                return false;
            }
            return true;
        } catch (...) {
            endInitialImport();
            throw;
        }
    }
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    if (!impl_->attached || impl_->initialImport || scalar(db, "SELECT EXISTS(SELECT 1 FROM dataset)")) return false;
    // The first load mostly appends pages. A rollback journal only needs
    // preimages of existing pages, while WAL would write every new page twice.
    const Statement mode(db, "PRAGMA main.journal_mode=DELETE");
    impl_->initialImport = mode.row() && mode.text(0) == "delete";
    return impl_->initialImport;
}

void FeatureStore::endInitialImport() {
    for (auto& shard : shards_) shard->endInitialImport();
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->initialImport) return;
    execute(impl_->database.get(), "PRAGMA main.journal_mode=WAL");
    impl_->initialImport = false;
}

void FeatureStore::commitDeferred() {
    for (auto& shard : shards_) shard->commitDeferred();
    const std::lock_guard lock(impl_->mutex);
    impl_->commitShared();
    if (auto failure = std::exchange(impl_->sharedFailure, nullptr)) std::rethrow_exception(failure);
}

void FeatureStore::deferCommitSync(bool deferred) {
    deferCommitSync(deferred, shards_.empty() ? 1 : static_cast<int>(shards_.size()));
}

void FeatureStore::deferCommitSync(bool deferred, int writers) {
    for (auto& shard : shards_) shard->deferCommitSync(deferred, writers);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    if (!deferred) {
        impl_->commitShared();
        impl_->sharedFailure = nullptr;
    }
    if (deferred != impl_->deferred) {
        // Cells rewrite the same index pages. Allow 256 MiB of WAL in total
        // between checkpoints, so each one copies fewer stale versions.
        if (deferred) impl_->autocheckpoint = scalar(db, "PRAGMA wal_autocheckpoint");
        const auto pages = deferred ? std::max<sqlite3_int64>(impl_->autocheckpoint, 65536 / writers)
                                    : impl_->autocheckpoint;
        execute(db, ("PRAGMA wal_autocheckpoint = " + std::to_string(pages)).c_str());
    }
    impl_->deferred = deferred;
    execute(db, deferred ? "PRAGMA main.synchronous = NORMAL" : "PRAGMA main.synchronous = FULL");
    if (deferred) return;
    // Only this connection writes, so it opened the WAL for any frame.
    sqlite3_file* wal{};
    if (sqlite3_file_control(db, "main", SQLITE_FCNTL_JOURNAL_POINTER, &wal) != SQLITE_OK || !wal || !wal->pMethods)
        return;
    prep::Timer timer(prep::fileSync);
    sqlite::check(db, wal->pMethods->xSync(wal, SQLITE_SYNC_NORMAL), "Sync chart feature WAL");
}

void FeatureStore::stageGroup(const std::function<void(const GroupWriter&)>& prepare, std::stop_token stop) {
    if (!shards_.empty()) {
        // Open all transactions before posting any work. Join the workers
        // before the first commit. Inventory publication follows every commit.
        std::atomic<bool> failed{};
        const auto open = [&](auto& self, std::size_t index) -> void {
            if (index < shards_.size()) {
                shards_[index]->stageGroup([&](const GroupWriter&) { self(self, index + 1); }, stop);
                return;
            }
            prepare([&](const DatasetVersionRef& version, const ChartRecordSource& records,
                        std::stop_token token, const WhileQueued& work) {
                try {
                    if (write(version, records, true, token, true, work) != StageResult::written)
                        throw std::runtime_error("Chart already staged during initial import");
                } catch (...) {
                    failed = true;
                    throw;
                }
            });
            if (failed) throw std::runtime_error("Incomplete chart feature group");
        };
        return open(open, 0);
    }
    checkStop(stop);
    std::unique_lock lock(impl_->mutex);
    if (!impl_->initialImport) throw std::logic_error("Grouped staging requires a fresh feature index");
    auto* db = impl_->database.get();
    Transaction transaction(db, false);
    // Do not take a write lock on the attached inventory.
    execute(db, "UPDATE main.dataset SET managed=managed WHERE 0");
    std::atomic<bool> failed{};
    lock.unlock();
    try {
        prepare([&](const DatasetVersionRef& version, const ChartRecordSource& records,
                    std::stop_token token, const WhileQueued& work) {
            try {
                if (write(version, records, true, token, true, work) != StageResult::written) {
                    throw std::runtime_error("Chart already staged during initial import");
                }
            } catch (...) {
                failed = true;
                throw;
            }
        });
    } catch (...) {
        lock.lock();
        throw;
    }
    lock.lock();
    checkStop(stop);
    if (failed) throw std::runtime_error("Incomplete chart feature group");
    const auto start = std::chrono::steady_clock::now();
    prep::Timer commitTimer(prep::commit);
    transaction.commit();
    if (impl_->profile) impl_->commitNs += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count();
}

namespace {
// One cell inside a deferred shared transaction. Failures roll back only
// this cell unless SQLite already abandoned the whole transaction. Only cells
// on the writer thread leave it open, for the next queued cell or the linger.
template <class Impl>
class SharedCell {
    Impl& impl_;
    bool queued_, done_{};

    [[nodiscard]] bool keep() const {
        // Other writers wait for about a second at most, within their busy timeout.
        return queued_ && std::chrono::steady_clock::now() - impl_.sharedSince < std::chrono::seconds(1);
    }
public:
    SharedCell(Impl& impl, bool queued) : impl_(impl), queued_(queued) {
        auto* db = impl_.database.get();
        if (impl_.shared && sqlite3_get_autocommit(db)) {
            // An earlier error made SQLite abandon the shared transaction.
            impl_.shared = false;
            if (!impl_.sharedFailure)
                impl_.sharedFailure = std::make_exception_ptr(std::runtime_error("Shared chart feature transaction rolled back"));
        }
        if (!impl_.shared) {
            execute(db, "BEGIN");
            try {
                // Take the main write lock without locking the attached inventory.
                execute(db, "UPDATE main.dataset SET managed=managed WHERE 0");
            } catch (...) {
                sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
                throw;
            }
            impl_.shared = true;
            impl_.sharedSince = std::chrono::steady_clock::now();
        }
        execute(db, "SAVEPOINT cell");
    }
    SharedCell(const SharedCell&) = delete;
    SharedCell& operator=(const SharedCell&) = delete;
    void release() {
        execute(impl_.database.get(), "RELEASE cell");
        done_ = true;
        if (!keep()) impl_.commitShared();
    }
    ~SharedCell() {
        if (done_) return;
        auto* db = impl_.database.get();
        if (!sqlite3_get_autocommit(db) &&
            sqlite3_exec(db, "ROLLBACK TO cell; RELEASE cell", nullptr, nullptr, nullptr) == SQLITE_OK) {
            if (keep()) return;
            try {
                impl_.commitShared();
            } catch (...) {
            }
            return;
        }
        if (!sqlite3_get_autocommit(db)) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        impl_.shared = false;
        if (!impl_.sharedFailure)
            impl_.sharedFailure = std::make_exception_ptr(std::runtime_error("Shared chart feature transaction rolled back"));
    }
};
} // namespace

FeatureStore::StageResult FeatureStore::write(const DatasetVersionRef& version, const ChartRecordSource& records,
                                             bool managed, std::stop_token stop, bool grouped, const WhileQueued& work) {
    checkStop(stop);
    if (!shards_.empty())
        return route(version.source, version.member, true).write(version, records, managed, stop, grouped, work);
    using Clock = std::chrono::steady_clock;
    const bool profile = impl_->profile;
    const auto now = [profile] { return profile ? Clock::now() : Clock::time_point{}; };
    const auto ns = [&](Clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(now() - start).count();
    };
    std::optional<EncodedCell> prepared;
    std::optional<ResourceReservation> reservation;
    if (managed && impl_->writer) {
        const auto start = now();
        if (impl_->resources) reservation = impl_->resources->tryReserve(ResourceKind::preparation, EncodedCell::budget);
        if (!impl_->resources || reservation) {
            try {
                prepared.emplace(records, stop, reservation ? &*reservation : nullptr, impl_->admitted);
            } catch (const EncodedCell::Overflow&) {
                reservation.reset();
            }
        }
        if (profile) impl_->encodeNs += ns(start);
    }
    const auto queued = now();
    const auto persist = [&]() -> StageResult {
        const std::lock_guard lock(impl_->mutex);
        WriterSlot slot(impl_->gate.get(), profile && prep::enabled);
        checkStop(stop);
        const auto started = now();
        if (profile) impl_->queueNs += ns(queued);
        if (managed && !impl_->attached) throw std::logic_error("Bind a generation inventory before staging charts");
        const auto& [source, member, fingerprint] = version;
        auto* db = impl_->database.get();
        std::optional<Transaction> transaction;
        std::optional<SharedCell<Impl>> cell;
        const auto release = [&] {
            if (transaction) transaction->commit();
            if (cell) cell->release();
        };
        if (grouped) {
            if (!impl_->initialImport || sqlite3_get_autocommit(db))
                throw std::runtime_error("Initial feature transaction aborted");
        } else if (impl_->deferred) {
            cell.emplace(*impl_, prepared.has_value());
        } else {
            transaction.emplace(db, false);
        }
        // Start the main WAL write before reading completeness. BEGIN IMMEDIATE
        // would also reserve a writer on the attached inventory during indexing.
        if (transaction) execute(db, "UPDATE main.dataset SET managed=managed WHERE 0");
        if (generationOrder(db, source, member, fingerprint)) {
            if (managed) {
                // Adopt standalone rows without hiding previously visible data
                // while the first inventory head is being prepared.
                const Statement adopt(db, "UPDATE dataset SET managed=2 WHERE managed=0 AND "
                                          "source=?1 AND member=?2 AND fingerprint=?3");
                adopt.bind(1, source);
                adopt.bind(2, member);
                adopt.bind(3, fingerprint);
                adopt.run();
                checkStop(stop);
                release();
            }
            return StageResult::retained;
        }
        if (!managed) {
            if (impl_->attached) throw std::logic_error("Direct replacement is unavailable for a generation-managed index");
            removeDatasets(db, impl_->forms, "SELECT id FROM dataset WHERE source=?1 AND member=?2 AND managed=0",
                           {source, member}, stop);
        }
        const Statement insertDataset(db, R"sql(
            INSERT INTO dataset (source, member, fingerprint, cell, standard, edition, update_number, producer,
                horizontal_crs, depth_units, elevation_units, depth_datum, elevation_datum, compilation_scale,
                usage_band, source_attributes, managed, attribute_workspace)
            VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18)
        )sql", &impl_->statements);
        const auto& meta = records.metadata;
        insertDataset.bind(1, source);
        insertDataset.bind(2, member);
        insertDataset.bind(3, fingerprint);
        insertDataset.bind(4, meta.cell);
        insertDataset.bindSymbol(5, meta.standard == EncStandard::s101 ? "S-101" : "S-57");
        insertDataset.bind(6, meta.edition);
        insertDataset.bind(7, meta.update);
        insertDataset.bind(8, meta.producer);
        insertDataset.bindSymbol(9, meta.horizontalCrs);
        insertDataset.bindSymbol(10, meta.depthUnits);
        insertDataset.bindSymbol(11, meta.elevationUnits);
        insertDataset.bindSymbol(12, meta.depthDatum);
        insertDataset.bindSymbol(13, meta.elevationDatum);
        insertDataset.bind(14, static_cast<sqlite3_int64>(meta.compilationScale));
        insertDataset.bind(15, static_cast<sqlite3_int64>(meta.usageBand));
        // A streamed cell compresses only if its encoder heap fits now. Its
        // rows are valid in their plain forms too.
        std::optional<ResourceReservation> encoding;
        std::optional<RecordEncoder> streaming;
        if (!prepared) {
            auto forms = impl_->admitted;
            if (forms.compress && impl_->resources) {
                encoding = impl_->resources->tryReserve(ResourceKind::preparation, RecordEncoder::streamingBytes());
                forms.compress = encoding.has_value();
            }
            streaming.emplace(meta, forms);
            if (forms.compress && impl_->resources) {
                streaming->reserveReference = [resources = impl_->resources](std::size_t bytes) {
                    return resources->tryReserve(ResourceKind::preparation, bytes);
                };
            }
        }
        auto& encoder = prepared ? prepared->encoder : *streaming;
        auto& extensions = encoder.extensions;
        insertDataset.bind(16, encoder.metadata.data());
        insertDataset.bind(18, static_cast<sqlite3_int64>(fieldWorkspace(meta.sourceAttributes)));
        insertDataset.bind(17, static_cast<sqlite3_int64>(managed));
        insertDataset.run();
        const auto datasetId = sqlite3_last_insert_rowid(db);
        const Statement insertRecord(db, R"sql(
            INSERT INTO dataset_record (dataset_id, ordinal, record_kind, source_id, source_type, type, conversion,
                name, west, south, east, north, scale_minimum, scale_maximum, workspace, header_bytes, owner, payload, geometry, wkb_bytes)
            VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20)
        )sql", &impl_->statements);
        const Statement insertLink(db, R"sql(
            INSERT INTO dataset_link (dataset_id, record_ordinal, ordinal, target_kind, target_layer, target_id,
                association, role) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
        )sql", &impl_->statements);
        const Statement insertExtent(db, "INSERT INTO feature_extent VALUES (?1, ?2, ?3, ?4, ?5)", &impl_->statements);
        const Statement insertText(db, "INSERT INTO feature_text(rowid, type, source_type, name, attributes) "
                                       "VALUES (?1, ?2, ?3, ?4, ?5)", &impl_->statements);
        Xxh64 search;
        sqlite3_int64 parentId = 0, ordinal = 0;
        const auto insert = [&](const ChartFeature& record, feature_model_codec::View payload, const Bytes& geometry,
                                std::int64_t wkb, std::size_t workspace, bool searchable, bool shared,
                                std::string_view name, const std::string& text, const auto& extent) {
            checkStop(stop);
            if (ordinal == std::numeric_limits<sqlite3_int64>::max() || (wkb < 0 && !shared)) invalidModel();
            insertRecord.bind(1, datasetId);
            insertRecord.bind(2, ordinal);
            insertRecord.bind(3, static_cast<sqlite3_int64>(record.kind));
            insertRecord.bindId(4, record.kind, record.sourceId);
            insertRecord.bindSymbol(5, record.sourceType);
            insertRecord.bindSymbol(6, record.type);
            insertRecord.bindSymbol(7, record.conversion);

            if (searchable) insertRecord.bind(8, name);
            if (record.bounds) {
                insertRecord.bindExact(9, record.bounds->minX);
                insertRecord.bindExact(10, record.bounds->minY);
                insertRecord.bindExact(11, record.bounds->maxX);
                insertRecord.bindExact(12, record.bounds->maxY);
            }
            insertRecord.bindExact(13, record.scaleMinimum);
            insertRecord.bindExact(14, record.scaleMaximum);
            insertRecord.bind(15, static_cast<sqlite3_int64>(workspace));
            insertRecord.bind(16, static_cast<sqlite3_int64>(record.sourceId.size() + record.sourceType.text().size() +
                record.type.text().size() + std::string_view(record.conversion).size()));
            if (shared) insertRecord.bind(17, parentId);
            else insertRecord.bind(18, payload);
            if (wkb) insertRecord.bind(20, static_cast<sqlite3_int64>(wkb));
            insertRecord.runWithGeometry(19, geometry);
            const auto id = sqlite3_last_insert_rowid(db);
            parentId = id;
            if (searchable) {
                if (extent) {
                    const auto begin = now();
                    insertExtent.bind(1, id);
                    insertExtent.bind(2, extent->west);
                    insertExtent.bind(3, extent->east);
                    insertExtent.bind(4, extent->south);
                    insertExtent.bind(5, extent->north);
                    insertExtent.run();
                    if (profile) impl_->spatialNs += ns(begin);
                }
                hashSearchRow(search, id, record.type, record.sourceType, name, payload, workspace);
                const auto begin = now();
                insertText.bind(1, id);
                insertText.bind(2, record.type);
                insertText.bind(3, record.sourceType);
                insertText.bind(4, name);
                insertText.bind(5, text);
                insertText.run();
                if (profile) impl_->textNs += ns(begin);
            }
            for (std::size_t linkOrdinal = 0; linkOrdinal < record.links.size(); ++linkOrdinal) {
                checkStop(stop);
                const auto& link = record.links[linkOrdinal];
                insertLink.bind(1, datasetId);
                insertLink.bind(2, ordinal);
                insertLink.bind(3, static_cast<sqlite3_int64>(linkOrdinal));
                insertLink.bind(4, static_cast<sqlite3_int64>(link.kind));
                insertLink.bindSymbol(5, link.targetLayer);
                insertLink.bindId(6, link.kind, link.targetId);
                insertLink.bindSymbol(7, link.association);
                insertLink.bindSymbol(8, link.role);
                insertLink.run();
            }
            ++ordinal;
        };
        if (prepared) {
            for (const auto& row : prepared->rows)
                insert(row.header, row.payload, row.header.geometry, row.wkbBytes, row.workspace,
                       row.searchable, row.shared, row.name, row.text, row.extent);
        } else {
            records.replay([&](const ChartFeature& record) {
                checkStop(stop);
                encoder.encode(record, insert);
            });
        }
        checkStop(stop);
        hashPart(encoder.order, extensions.data());
        hashPart(search, extensions.data());
        const Statement count(db, "UPDATE dataset SET record_count=?2, extensions=?3, record_order=?4, "
                                  "search_digest=?5 WHERE id=?1", &impl_->statements);
        count.bind(1, datasetId);
        count.bind(2, ordinal);
        if (extensions.data().empty()) count.bindNull(3);
        else count.bind(3, extensions.data());
        count.bind(4, std::bit_cast<sqlite3_int64>(encoder.order.value()));
        count.bind(5, std::bit_cast<sqlite3_int64>(search.value()));
        count.run();
        if (profile) {
            if (prepared) ++impl_->encoded;
            else ++impl_->streamed;
            impl_->writeNs += ns(started);
        }
        if (transaction || cell) {
            const auto start = now();
            prep::Timer commitTimer(prep::commit);
            release();
            if (profile) impl_->commitNs += ns(start);
        }
        return StageResult::written;
    };
    // Future completion is the lifetime and error boundary for both group
    // rollback and the caller's mesh publication.
    if (prepared) return impl_->writer->submit(std::packaged_task<StageResult()>(persist), stop, work);
    return persist();
}

void FeatureStore::removeOlderMembers(std::string_view source, std::string_view fingerprint) {
    for (auto& shard : shards_) shard->removeOlderMembers(source, fingerprint);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    impl_->commitShared();
    Transaction transaction(db, false);
    removeDatasets(db, impl_->forms, "SELECT id FROM dataset WHERE source=?1 AND fingerprint<>?2 AND managed=0",
                   {source, fingerprint});
    transaction.commit();
}

bool FeatureStore::collectRetired(std::string_view fingerprint) {
    if (!shards_.empty()) {
        bool complete = true;
        for (auto& shard : shards_) complete &= shard->collectRetired(fingerprint);
        return complete;
    }
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->attached) throw std::logic_error("A generation inventory is required to collect indexed charts");
    auto* db = impl_->database.get();
    impl_->commitShared();
    Transaction transaction(db, false);
    const Statement keep(db, R"sql(
        SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r
        ON r.id=h.active OR r.id=h.previous WHERE h.collection='installed' AND r.fingerprint=?1 LIMIT 1
    )sql");
    keep.bind(1, fingerprint);
    if (keep.row()) return false;
    // An adopted standalone dataset remains a usable fallback until its first
    // managed successor becomes active, even if that preparation is abandoned.
    const std::string selected = R"sql(
        SELECT d.id FROM dataset d WHERE d.fingerprint=?1 AND (d.managed=1 OR (d.managed=2 AND (EXISTS (
            SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r ON h.active=r.id
            WHERE h.collection='installed' AND r.source=d.source AND r.member=d.member
        ) OR (d.member<>'' AND EXISTS (
            SELECT 1 FROM generation_inventory.catalogue c WHERE c.collection='local-archive:' || d.source
        )))))
    )sql";
    removeDatasets(db, impl_->forms, selected, {fingerprint});
    const Statement remaining(db, "SELECT 1 FROM dataset WHERE managed<>0 AND fingerprint=?1 LIMIT 1");
    remaining.bind(1, fingerprint);
    const bool collected = !remaining.row();
    transaction.commit();
    return collected;
}

// Local top K is sufficient for global top K. Limit concurrency to one
// task per physical file, and retry if publication straddled the reads.
template<class Query, class Less>
static auto queryShards(const std::vector<std::unique_ptr<FeatureStore>>& shards,
                        std::size_t limit, Query query, Less less) {
    using Rows = decltype(query(*shards.front()));
    for (int attempt = 0; ; ++attempt) {
        const auto before = shards.front()->revision().inventory;
        std::vector<std::future<Rows>> jobs;
        for (const auto& shard : shards)
            jobs.push_back(std::async(std::launch::async, query, std::cref(*shard)));
        Rows result;
        for (auto& job : jobs) {
            auto rows = job.get();
            result.insert(result.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        }
        if (before == shards.front()->revision().inventory) {
            std::stable_sort(result.begin(), result.end(), less);
            if (result.size() > limit) result.resize(limit);
            return result;
        }
        if (attempt == 2) throw std::runtime_error("Chart inventory changed during feature search");
    }
}

std::vector<FeatureSearchResult> FeatureStore::search(const FeatureSearch& query) const {
    if (!shards_.empty()) {
        return queryShards(shards_, query.limit, [&](const FeatureStore& store) { return store.search(query); },
            [](const FeatureSearchResult& a, const FeatureSearchResult& b) {
                return std::tie(a.rank, a.cell, a.sourceId, a.source, a.member) <
                       std::tie(b.rank, b.cell, b.sourceId, b.source, b.member);
            });
    }
    if (query.extent && !validExtent(*query.extent)) throw std::invalid_argument("Invalid feature search extent");
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const auto order = query.text.empty() ? " ORDER BY d.cell, f.source_id, f.id" :
                                          " ORDER BY rank, d.cell, f.source_id, f.id";
    const Statement rows(impl_->database.get(), "SELECT " + std::string(summaries) + (query.text.empty() ? ",0" : ",rank") + matching(query) + order + " LIMIT ?7",
                         &impl_->statements);
    bindQuery(rows, query);
    rows.bind(7, static_cast<sqlite3_int64>(std::min<std::size_t>(query.limit, std::numeric_limits<sqlite3_int64>::max())));
    std::vector<FeatureSearchResult> result;
    while (rows.row()) {
        result.push_back(summary(rows));
        result.back().rank = rows.real(12);
    }
    return result;
}

std::optional<StoredFeature> FeatureStore::feature(std::string_view source, std::string_view member,
                                                   std::string_view sourceId) const {
    if (!shards_.empty()) return route(source, member).feature(source, member, sourceId);
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const Statement row(impl_->database.get(), "SELECT " + std::string(summaries) +
        ", coalesce(f.payload,p.payload), d.extensions, f.geometry, f.scale_minimum, f.scale_maximum, f.workspace, f.wkb_bytes"
        ", CASE WHEN f.wkb_bytes < 0 THEN p.geometry END, f.dataset_id, f.ordinal" +
        std::string(features) +
        " LEFT JOIN dataset_record p ON p.id=f.owner AND p.dataset_id=f.dataset_id AND p.ordinal=f.ordinal-1"
        " JOIN visible_dataset v ON v.id=d.id WHERE d.source=?1 AND d.member=?2 AND f.source_id=?3"
        " AND f.record_kind=0 AND f.name IS NOT NULL LIMIT 2");
    row.bind(1, source);
    row.bind(2, member);
    row.bind(3, sourceId);
    if (!row.row()) return std::nullopt;
    ChartFeature model;
    decodeFields(model, row.bytes(12), ExtensionView(row.bytes(13)), row.integer(17), impl_->forms);
    StoredFeature result{summary(row), attributesJson(model.attributes), attributesJson(model.sourceAttributes),
                         impl_->forms.geometry(row, 14, 18, 19, 20, 21), row.exact(15), row.exact(16)};
    if (row.row()) return std::nullopt;
    return result;
}

std::optional<ChartDataset> FeatureStore::dataset(std::string_view source, std::string_view member) const {
    if (!shards_.empty()) return route(source, member).dataset(source, member);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const auto active = impl_->beginVisibleRead();
    return loadDataset(db, DatasetSnapshot(db, impl_->statements, source, member), impl_->forms);
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(std::string_view source, std::string_view member) const {
    if (!shards_.empty()) return route(source, member).metadata(source, member);
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->statements, source, member);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(const DatasetVersionRef& version) const {
    if (!shards_.empty()) return route(version.source, version.member).metadata(version);
    const std::lock_guard lock(impl_->mutex);
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->statements, version.source, version.member,
                                   version.fingerprint);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<ChartDataset> FeatureStore::dataset(const DatasetVersionRef& version) const {
    if (!shards_.empty()) return route(version.source, version.member).dataset(version);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    return loadDataset(db, DatasetSnapshot(db, impl_->statements, version.source, version.member,
                                           version.fingerprint), impl_->forms);
}

std::optional<ChartRecordSource> FeatureStore::records(const DatasetVersionRef& version, std::stop_token stop,
                                                      std::size_t cacheLimitKiB) const {
    if (!shards_.empty()) return route(version.source, version.member).records(version, stop, cacheLimitKiB);
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const auto* filename = sqlite3_db_filename(db, "main");
    if (!filename || !*filename) throw std::logic_error("Record replay requires a file-backed feature store");
    const Options options{cacheLimitKiB ? std::min(impl_->pageCacheKiB, cacheLimitKiB) : impl_->pageCacheKiB,
                          impl_->resources};
    const auto replay = [version, stop, path = std::filesystem::path(filename), options](
                            const auto& consume, std::optional<RecordKind> kind = {},
                            std::span<const std::string_view> sourceTypes = {},
                            ChartRecordLinks associations = ChartRecordLinks::required, std::stop_token replayStop = {},
                            const ChartClassFilter& select = {}) {
        checkStop(stop);
        checkStop(replayStop);
        // Run long record scans on their own bounded read connection. Consumers
        // may stage another generation in the source store during replay.
        const Impl reader(path, Mode::readOnly, options, true);
        const auto db = reader.database.get();
        const DatasetSnapshot snapshot(db, reader.statements, version.source, version.member, version.fingerprint);
        const auto count = snapshot.recordCount();
        if (!count) throw std::runtime_error("Chart feature records were retired before replay");
        replayRecords(db, snapshot, *count, reader.forms, consume, stop, kind, sourceTypes, associations, replayStop,
                      select);
    };
    return ChartRecordSource{snapshot.metadata(),
        [replay](const ChartRecordConsumer& consume) {
            replay([&](const ChartFeature& record, std::size_t) { consume(record); });
        },
        [replay](RecordKind kind, const IndexedChartRecordConsumer& consume, const ChartClassFilter& select) {
            replay(consume, kind, {}, ChartRecordLinks::required, {}, select);
        },
        [replay](std::span<const std::string_view> types, ChartRecordLinks associations,
                 const IndexedChartRecordConsumer& consume, std::stop_token replayStop) {
            replay(consume, std::nullopt, types, associations, replayStop);
        }};
}

std::optional<ChartFeature> FeatureStore::record(const DatasetVersionRef& version, const ChartRecordKey& key) const {
    if (!shards_.empty()) return route(version.source, version.member).record(version, key);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const auto found = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (found.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.record(found.ordinal);
}

std::optional<ChartFeature> FeatureStore::metadataRecord(const DatasetVersionRef& version,
    const ChartRecordKey& key, ResourceReservation& workspace, std::stop_token stop) const {
    if (!shards_.empty()) return route(version.source, version.member).metadataRecord(version, key, workspace, stop);
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const auto found = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (found.resolution != LinkResolution::resolved) return std::nullopt;
    const Statement size(db, R"sql(
        SELECT r.workspace, coalesce(abs(r.wkb_bytes), length(r.geometry), 0), r.header_bytes
        FROM dataset_record r
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
    size.bind(1, snapshot.id());
    size.bind(2, found.ordinal);
    if (!size.row()) return std::nullopt;
    // Includes OGR/GEOS representations of spatial primitives retained while
    // resolving the observation as well as the decoded normalized record.
    const auto bytes = recordWorkspace(size, 2048, {1, 12, 2});
    constexpr std::size_t maximum = 1024 * 1024;
    const auto held = workspace.bytes();
    if (bytes > maximum || !workspace.tryGrow(bytes)) {
        throw ResourcePressure("Linked chart metadata working memory");
    }
    // Keep the charge only for a returned record. A refused decoder must
    // not block the caller's next link.
    try {
        checkStop(stop);
        return lookup.record(found.ordinal, false);
    } catch (...) {
        workspace.shrink(held);
        throw;
    }
}

std::optional<ChartFeature> FeatureStore::recordAtOrdinal(const DatasetVersionRef& version, std::size_t ordinal) const {
    if (!shards_.empty()) return route(version.source, version.member).recordAtOrdinal(version, ordinal);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot, impl_->forms).record(static_cast<sqlite3_int64>(ordinal));
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          const ChartRecordKey& key) const {
    if (!shards_.empty()) return route(version.source, version.member).resolveLinks(version, key);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const auto source = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (source.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.resolveLinks(source.ordinal);
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          std::size_t ordinal) const {
    if (!shards_.empty()) return route(version.source, version.member).resolveLinks(version, ordinal);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot, impl_->forms).resolveLinks(static_cast<sqlite3_int64>(ordinal));
}

std::optional<StoredInspection> FeatureStore::inspect(const DatasetVersionRef& version,
    std::size_t ordinal, std::optional<std::size_t> firstLink, std::size_t byteBudget, std::stop_token stop,
    InspectionLinkFilter filter, bool includeGeometry) const {
    if (!shards_.empty())
        return route(version.source, version.member).inspect(version, ordinal, firstLink, byteBudget, stop, filter, includeGeometry);
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const sqlite::Progress progress(db, 256, stop);
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;

    StoredInspection result;
    const auto admit = [&](std::size_t bytes, std::size_t factor = 1) {
        if (bytes > (byteBudget - result.bytesUsed) / factor) {
            result.limited = true;
            return false;
        }
        result.bytesUsed += bytes * factor;
        return true;
    };
    // Check SQLite lengths before copying an optional payload out of its
    // row. Include headroom for decoded attributes and GDAL/overlay geometry.
    const Statement size(db, R"sql(
        SELECT r.workspace, coalesce(abs(r.wkb_bytes), length(r.geometry), 0), r.header_bytes
        FROM dataset_record r
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
    const Statement record(db, R"sql(
        SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
            CASE WHEN ?3 THEN coalesce(r.payload,p.payload) END, CASE WHEN ?4 THEN r.geometry END,
            r.west, r.south, r.east, r.north, r.scale_minimum, r.scale_maximum, r.workspace,
            CASE WHEN ?4 THEN r.wkb_bytes END, CASE WHEN ?4 AND r.wkb_bytes < 0 THEN p.geometry END, r.dataset_id
        FROM dataset_record r LEFT JOIN dataset_record p
            ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
    const auto read = [&](sqlite3_int64 identity, bool includeGeometry) -> std::optional<InspectionRecord> {
        checkStop(stop);
        size.bind(1, snapshot.id());
        size.bind(2, identity);
        if (!size.row()) invalidModel();
        const auto payloadBytes = static_cast<std::size_t>(size.integer(0));
        const auto geometryBytes = static_cast<std::size_t>(size.integer(1));
        const auto headerBytes = static_cast<std::size_t>(size.integer(2));
        size.reset();
        if (!admit(sizeof(InspectionRecord) + 128) || !admit(headerBytes, 2)) return std::nullopt;
        const bool attributes = admit(payloadBytes);
        const bool geometry = includeGeometry && admit(geometryBytes, 12);
        record.bind(1, snapshot.id());
        record.bind(2, identity);
        record.bind(3, static_cast<sqlite3_int64>(attributes));
        record.bind(4, static_cast<sqlite3_int64>(geometry));
        if (!record.row()) invalidModel();
        FeatureVocabulary vocabulary;
        auto feature = readRecord(record, snapshot.extensions(), impl_->forms, attributes);
        record.reset();
        std::string name(nameOf(feature));
        return InspectionRecord{std::move(feature), std::move(name), !attributes,
                                includeGeometry && !geometry && geometryBytes > 0};
    };

    if (!firstLink) {
        result.record = read(static_cast<sqlite3_int64>(ordinal), includeGeometry);
        result.datasetAttributesOmitted = !admit(snapshot.sourceAttributeBytes());
        result.dataset = snapshot.summary(!result.datasetAttributesOmitted);
        return result;
    }

    result.dataset = snapshot.summary(false);
    constexpr std::size_t pageSize = 16;
    if (*firstLink > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())) return result;
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const Statement links(db, R"sql(
        SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role,
            192 + length(CAST(target_layer AS BLOB)) + length(CAST(target_id AS BLOB)) +
            length(CAST(association AS BLOB)) + length(CAST(role AS BLOB))
        FROM dataset_link WHERE dataset_id = ?1 AND record_ordinal = ?2 AND ordinal >= ?3
            AND (?5 = 0 OR target_kind IN (1, 2) OR target_layer IN (?6, ?7))
        ORDER BY ordinal LIMIT ?4
    )sql", snapshot.statements());
    links.bind(1, snapshot.id());
    links.bind(2, static_cast<sqlite3_int64>(ordinal));
    links.bind(3, static_cast<sqlite3_int64>(*firstLink));
    links.bind(4, static_cast<sqlite3_int64>(pageSize + 1));
    const bool metadata = filter == InspectionLinkFilter::metadata;
    links.bind(5, static_cast<sqlite3_int64>(metadata));
    links.bindSymbol(6, "M_SREL");
    links.bindSymbol(7, "QualityOfSurvey");
    std::size_t examined{};
    while (links.row()) {
        checkStop(stop);
        if (links.integer(1) < 0) invalidModel();
        if (examined++ == pageSize) {
            result.nextLink = static_cast<std::size_t>(links.integer(1));
            break;
        }
        if (!admit(sizeof(InspectionLink) * 2 + sizeof(std::size_t) * 12) ||
            !admit(static_cast<std::size_t>(links.integer(7)), 2)) continue;
        auto link = readLink(links);
        const auto target = lookup.locate(link.kind, link.targetId, link.targetLayer);
        InspectionLink item{std::move(link), target.resolution, {}, {}};
        if (target.resolution == LinkResolution::resolved) {
            item.targetOrdinal = static_cast<std::size_t>(target.ordinal);
            item.target = read(target.ordinal, metadata && item.link.kind == RecordKind::spatial);
        }
        result.links.push_back(std::move(item));
    }
    return result;
}

std::optional<ChartDataset> FeatureStore::subset(const DatasetVersionRef& version, FeatureQueryExtent extent,
                                                 std::size_t limit, std::stop_token stop) const {
    if (!shards_.empty()) return route(version.source, version.member).subset(version, extent, limit, stop);
    if (!validExtent(extent)) throw std::invalid_argument("Invalid feature search extent");
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    ChartDataset result{snapshot.metadata(), {}};
    if (limit == 0) return result;

    GeometryExtent shape(extent);
    std::vector<sqlite3_int64> pending;
    std::unordered_set<sqlite3_int64> selected;
    {
        const FeatureSearch query{{}, {}, extent};
        const Statement candidates(db, "SELECT f.ordinal, f.id" + matching(query,
            {}, false) + " AND d.id = ?7 ORDER BY f.ordinal");
        // Keep the spatial ordering step small even when the matching records
        // have large WKB and only a few exact intersections are requested.
        const Statement geometry(db, std::string(geometryById));
        bindQuery(candidates, query);
        candidates.bind(7, snapshot.id());
        while (pending.size() < limit && candidates.row()) {
            checkStop(stop);
            geometry.bind(1, candidates.integer(1));
            if (!geometry.row()) invalidModel();
            const bool matches = shape.intersects(impl_->forms.geometry(geometry, 0, 1, 2, 3, 4)).value_or(false);
            geometry.reset();
            if (matches) {
                const auto ordinal = candidates.integer(0);
                pending.push_back(ordinal);
                selected.insert(ordinal);
            }
        }
    }

    const RecordLookup lookup(db, snapshot, impl_->forms);
    std::vector<std::pair<sqlite3_int64, ChartFeature>> records;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        checkStop(stop);
        const auto ordinal = pending[i];
        auto record = lookup.record(ordinal);
        for (const auto& link : record.links) {
            checkStop(stop);
            const auto target = lookup.locate(link.kind, link.targetId, link.targetLayer);
            if (target.resolution == LinkResolution::resolved && selected.insert(target.ordinal).second) {
                pending.push_back(target.ordinal);
            }
        }
        records.emplace_back(ordinal, std::move(record));
    }
    std::ranges::sort(records, {}, &std::pair<sqlite3_int64, ChartFeature>::first);
    result.features.reserve(records.size());
    for (auto& [ordinal, record] : records) result.features.push_back(std::move(record));
    return result;
}

bool FeatureStore::visitVersionSpatialRecords(const DatasetVersionRef& version, FeatureQueryExtent extent,
    std::span<const std::string_view> types,
    const std::function<void(std::size_t, const ChartFeature&)>& visitor, std::stop_token stop) const {
    if (!shards_.empty()) return route(version.source, version.member).visitVersionSpatialRecords(version, extent, types, visitor, stop);
    if (!validExtent(extent)) throw std::invalid_argument("Invalid feature search extent");
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const sqlite::Progress progress(db, 512, stop);

    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count) return false;

    // Keep the ordered result to identifiers so SQLite never sorts feature blobs.
    std::string classes;
    if (!types.empty()) {
        std::string parameters;
        for (std::size_t i = 0; i < types.size(); ++i) {
            if (i != 0) parameters += ',';
            parameters += '?' + std::to_string(i + 8);
        }
        classes = " AND (f.type IN (" + parameters + ") OR f.source_type IN (" + parameters + "))";
    }
    const FeatureSearch query{{}, {}, extent};
    // A detailed relief tile usually touches a small fraction of a cell. SQLite's
    // generic join plan walks every feature in the version and probes the R-tree
    // by rowid. Drive the join from spatial hits when that is the smaller scan.
    std::string from;
    if (extent.west <= extent.east && *count >= 256) {
        const Statement many(db, std::string(localBoxes) + " LIMIT 1 OFFSET ?5");
        bindQuery(many, query);
        many.bind(5, static_cast<sqlite3_int64>(std::min<std::size_t>(2048, *count / 8)));
        if (!many.row()) {
            from = " FROM (" + std::string(localBoxes) + ") e CROSS JOIN dataset_record f ON f.id = e.id"
                   " WHERE f.dataset_id = ?7 AND f.name IS NOT NULL";
        }
    }
    if (from.empty()) {
        from = matching(query, {}, false, true) + " AND d.id = ?7";
    }
    const Statement candidates(db, "SELECT f.ordinal, f.id" + from + classes + " ORDER BY f.ordinal");
    const Statement sizes(db, R"sql(
        SELECT r.workspace, coalesce(abs(r.wkb_bytes), length(r.geometry)), r.header_bytes, (SELECT coalesce(sum(384 + length(CAST(l.target_layer AS BLOB)) +
            length(CAST(l.target_id AS BLOB)) + length(CAST(l.association AS BLOB)) + length(CAST(l.role AS BLOB))), 0) FROM dataset_link l
            WHERE l.dataset_id = r.dataset_id AND l.record_ordinal = r.ordinal)
        FROM dataset_record r WHERE r.id = ?1
    )sql");
    const Statement geometry(db, std::string(geometryById));
    bindQuery(candidates, query);
    candidates.bind(7, snapshot.id());
    for (std::size_t i = 0; i < types.size(); ++i) candidates.bindSymbol(static_cast<int>(i + 8), types[i]);
    const RecordLookup lookup(db, snapshot, impl_->forms);
    GeometryExtent shape(extent, GeometryExtent::Longitude::continuous);
    // The candidate statement holds one read snapshot for the whole visit.
    const StoredForms::EdgeScope edges(impl_->forms);
    bool complete = true;
    while (candidates.row()) {
        checkStop(stop);
        const auto ordinal = candidates.integer(0);
        const auto id = candidates.integer(1);
        if (ordinal < 0 || static_cast<std::size_t>(ordinal) >= *count) invalidModel();
        ResourceReservation recordCharge;
        if (impl_->resources) {
            sizes.bind(1, id);
            if (!sizes.row()) invalidModel();
            // Includes decoded geometry for the exact predicate and space for the
            // decoded model and link identifiers retained during the callback.
            const auto bytes = recordWorkspace(sizes, 4096, {1, 8, 2, 1});
            sizes.reset();
            auto charge = impl_->resources->tryReserve(ResourceKind::query, bytes);
            if (!charge) throw ResourcePressure("Chart spatial record working memory");
            recordCharge = std::move(*charge);
        }
        geometry.bind(1, id);
        if (!geometry.row()) invalidModel();
        const auto matches = geometry.null(1) ? shape.intersects(geometry.bytes(0))
                                              : shape.intersects(impl_->forms.geometry(geometry, 0, 1, 2, 3, 4));
        geometry.reset();
        if (!matches) complete = false;
        else if (*matches) visitor(static_cast<std::size_t>(ordinal), lookup.record(ordinal));
    }
    checkStop(stop);
    return complete;
}

std::vector<NearbyFeature> FeatureStore::nearby(double lon, double lat, double radiusNm,
                                                std::string_view type, std::size_t limit) const {
    if (!(lon >= -180 && lon <= 180 && lat >= -90 && lat <= 90 && radiusNm > 0 &&
          radiusNm <= std::numbers::pi * earthRadiusMetres / metresPerNm)) {
        throw std::invalid_argument("Invalid nearby feature position or radius");
    }
    if (limit == 0) return {};
    const auto less = [](const NearbyFeature& left, const NearbyFeature& right) {
        return std::tie(left.distanceNm, left.feature.source, left.feature.member, left.feature.sourceId) <
               std::tie(right.distanceNm, right.feature.source, right.feature.member, right.feature.sourceId);
    };
    if (!shards_.empty()) {
        return queryShards(shards_, limit, [&](const FeatureStore& store) {
            return store.nearby(lon, lat, radiusNm, type, limit);
        }, less);
    }
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    OGRSpatialReference local(wgs84);
    local.SetAE(lat, lon, 0, 0);
    using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)>;
    const Transform transform(OGRCreateCoordinateTransformation(&wgs84, &local), OCTDestroyCoordinateTransformation);
    if (!transform) throw std::runtime_error("Cannot create nearby feature projection");

    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const auto radiusMetres = radiusNm * metresPerNm;
    const FeatureSearch query{{}, std::string(type), searchExtent(lon, lat, radiusMetres)};
    const Statement rows(impl_->database.get(), "SELECT " + std::string(summaries) + ", f.geometry, f.wkb_bytes, " +
                         std::string(derivedOwner) + ", f.dataset_id, f.ordinal" + matching(query));
    bindQuery(rows, query);
    const NearbyProjection projection(lon, lat, radiusMetres);
    const OGRPoint origin(0, 0);
    std::vector<NearbyFeature> nearby;
    while (rows.row()) {
        const auto shape = readGeometry(impl_->forms.geometry(rows, 12, 13, 14, 15, 16));
        if (!shape) continue;
        projection.compact(*shape);
        if (shape->IsEmpty()) continue;
        if (shape->transform(transform.get()) != OGRERR_NONE) continue;
        const auto distance = shape->Distance(&origin);
        if (distance < 0 || !std::isfinite(distance) || distance > radiusMetres) continue;
        NearbyFeature match{summary(rows), distance / metresPerNm};
        if (nearby.size() == limit) {
            if (!less(match, nearby.front())) continue;
            std::pop_heap(nearby.begin(), nearby.end(), less);
            nearby.pop_back();
        }
        nearby.push_back(std::move(match));
        std::push_heap(nearby.begin(), nearby.end(), less);
    }
    std::sort_heap(nearby.begin(), nearby.end(), less);
    return nearby;
}

FeatureStore::Revision FeatureStore::revision() const {
    if (!shards_.empty()) {
        Revision result{};
        for (const auto& shard : shards_) {
            const auto rev = shard->revision();
            result.data += rev.data;
            result.inventory += rev.inventory;
            result.writes += rev.writes;
        }
        return result;
    }
    const std::lock_guard lock(impl_->mutex);
    return impl_->revision();
}

SpatialCandidateScan FeatureStore::visitSpatialCandidates(FeatureQueryExtent extent, std::string_view type,
    const std::optional<SpatialQueryCursor>& cursor, std::size_t candidateLimit,
    const std::function<void(const IndexedFeature&)>& coverageVisitor,
    const std::function<bool(const IndexedFeature&)>& visitor, std::stop_token stop) const {
    if (!validExtent(extent)) throw std::invalid_argument("Invalid navigation query extent");
    if (candidateLimit == 0) throw std::invalid_argument("A spatial candidate limit must be positive");
    if (stop.stop_requested()) return {.next = {}, .cancelled = true};
    std::array bounds{extent.west, extent.south, extent.east, extent.north};
    for (auto& coordinate : bounds) {
        if (coordinate == 0) coordinate = 0.0; // Both signs of zero describe the same extent.
    }
    Xxh64 hash;
    hash.add(bounds.data(), bounds.size() * sizeof(bounds.front()));
    if (!type.empty()) hash.add(type.data(), type.size());
    const auto scope = hash.value();
    if (cursor && cursor->candidateScope != scope) {
        return {.next = {}, .cursorScopeMismatch = true};
    }
    std::vector<Impl*> parts;
    if (shards_.empty()) parts.push_back(impl_.get());
    for (const auto& shard : shards_) parts.push_back(shard->impl_.get());
    std::vector<std::unique_lock<std::mutex>> locks;
    for (auto* part : parts) locks.emplace_back(part->mutex);
    SpatialCandidateScan result;
    try {
        const auto version = [&] {
            SpatialQueryCursor state{impl_->connectionId, 0, 0, 0, 0, scope};
            for (auto* part : parts) {
                const auto rev = part->revision();
                state.databaseRevision += rev.data;
                state.inventoryRevision += rev.inventory;
                state.writes += rev.writes;
            }
            return state;
        };
        const auto sameCatalogue = [](const SpatialQueryCursor& a, const SpatialQueryCursor& b) {
            return a.connection == b.connection && a.databaseRevision == b.databaseRevision &&
                a.inventoryRevision == b.inventoryRevision && a.writes == b.writes;
        };
        // Compare revisions bracketing the acquisition of both snapshots. A
        // commit between BEGIN's first reads and data_version must not stamp
        // the old inventory rows with a cursor for the new inventory.
        auto before = version();
        std::vector<ActiveRead> reads;
        auto state = before;
        for (int attempt = 0; ; ++attempt) {
            for (auto* part : parts) reads.emplace_back(part->beginVisibleRead(stop));
            if (stop.stop_requested()) return {.next = {}, .cancelled = true};
            state = version();
            if (sameCatalogue(before, state)) break;
            if (cursor || attempt == 1) return {.next = {}, .catalogueChanged = true};
            reads.clear();
            before = version();
        }
        if (cursor) {
            if (!sameCatalogue(*cursor, state)) return {.next = {}, .catalogueChanged = true};
            if (cursor->shard >= parts.size()) return {.next = {}, .cursorScopeMismatch = true};
            state.shard = cursor->shard;
            state.after = cursor->after;
        }

        const auto scan = [&](Impl& part, std::string_view selectedType, std::int64_t after,
                              bool coverageOnly, std::size_t& count, const auto& consume) {
            auto* db = part.database.get();
            const sqlite::Progress progress(db, 512, stop);
            const FeatureSearch query{{}, std::string(selectedType), extent};
            const auto classes = coverageOnly
                ? " AND (f.source_type = ?8 OR f.type = ?9)" : "";
            // Parallel preparation assigns row IDs in completion order. Use the
            // cursor's row ID only to recover the last accepted key in this
            // snapshot. The dataset identity and ordinal uniquely order ties.
            // Sort just the keys and one lookahead row. Fetch geometry only
            // when visiting a candidate, even for a broad geographic query.
            const Statement keys(db, "SELECT f.id" + matching(query, {}, true, true) + classes + R"sql(
                AND (?7 = 0 OR (d.cell, d.source, d.member, d.fingerprint, f.ordinal) > (
                    SELECT p.cell, p.source, p.member, p.fingerprint, r.ordinal
                    FROM dataset_record r JOIN dataset p ON p.id = r.dataset_id WHERE r.id = ?7
                ))
                ORDER BY d.cell, d.source, d.member, d.fingerprint, f.ordinal LIMIT ?10
            )sql", &part.statements);
            bindQuery(keys, query);
            keys.bind(7, static_cast<sqlite3_int64>(after));
            if (coverageOnly) {
                keys.bindSymbol(8, "M_COVR");
                keys.bindSymbol(9, "DataCoverage");
            }
            constexpr auto maxRows = std::numeric_limits<sqlite3_int64>::max();
            keys.bind(10, static_cast<sqlite3_int64>(std::min<std::uint64_t>(candidateLimit, maxRows - 1) + 1));
            const Statement rows(db, "SELECT " + std::string(summaries) + ", f.ordinal, f.geometry, f.wkb_bytes, " +
                std::string(derivedOwner) + ", f.dataset_id" + std::string(features) + " WHERE f.id = ?1",
                &part.statements);

            while (keys.row()) {
                if (stop.stop_requested()) {
                    result.cancelled = true;
                    return;
                }
                if (count == candidateLimit) {
                    if (coverageOnly) result.coverageCandidateLimit = true;
                    else {
                        result.candidateLimit = true;
                        result.next = state;
                    }
                    return;
                }
                ++count;
                const auto rowId = keys.integer(0);
                rows.bind(1, rowId);
                if (!rows.row()) invalidModel();
                serde::Buffer decoded;
                auto geometry = rows.bytes(13);
                if (!rows.null(14)) {
                    decoded = part.forms.geometry(rows, 13, 14, 15, 16, 12);
                    geometry = decoded;
                }
                IndexedFeature candidate{summary(rows), geometry, {}};
                candidate.details = [&] {
                    const auto& summary = candidate.summary;
                    const DatasetSnapshot snapshot(db, part.statements, summary.source, summary.member, summary.fingerprint);
                    if (!snapshot.available()) invalidModel();
                    IndexedFeatureDetails details{snapshot.summary(), {}, {}};
                    const auto ordinal = rows.integer(12);
                    const RecordLookup lookup(db, snapshot, part.forms);
                    details.record = lookup.record(ordinal);
                    details.links.reserve(details.record.links.size());
                    for (const auto& link : details.record.links) {
                        details.links.push_back(lookup.resolveLink(link));
                    }
                    return details;
                };
                if (!consume(candidate)) {
                    result.next = state;
                    return;
                }
                if (!coverageOnly) state.after = rowId;
                rows.reset();
            }
        };
        // Finish all coverage before the first object. Row IDs are local
        // to a file, so resume with both the shard and its keyset cursor.
        std::size_t coverage{}, candidates{};
        for (auto* part : parts) {
            scan(*part, {}, 0, true, coverage, [&](const IndexedFeature& candidate) {
                coverageVisitor(candidate);
                return true;
            });
            if (result.cancelled || result.coverageCandidateLimit) break;
        }
        while (!result.cancelled && state.shard < parts.size()) {
            scan(*parts[state.shard], type, state.after, false, candidates, visitor);
            if (result.next) break;
            ++state.shard;
            state.after = 0;
        }
    } catch (const std::runtime_error&) {
        if (!stop.stop_requested()) throw;
        result.cancelled = true;
    }
    if (stop.stop_requested()) result.cancelled = true;
    if (result.cancelled) result.next.reset();
    return result;
}

} // namespace chart
