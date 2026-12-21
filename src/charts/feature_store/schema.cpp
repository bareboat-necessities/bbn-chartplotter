/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/osea_product.hpp"
#include "platform/files.hpp"
#include "cache/cache_paths.hpp"
#include "charts/inventory_store.hpp"

namespace chart::feature_store_detail {

constexpr int applicationId = 0x42424E46; // BBNF

constexpr int priorSchemaVersion = 9;
static_assert(static_cast<int>(RecordKind::feature) == 0 && static_cast<int>(RecordKind::information) == 1 &&
              static_cast<int>(RecordKind::spatial) == 2);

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
                sqlite3_int64 created) {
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

std::string attachedDatasetViewSql() {
    // Probe revision_source_version first, then head_active. Without the
    // join order SQLite can walk every installed head once per dataset.
    return R"sql(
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
}

void setDatasetView(sqlite3* db, bool attached) {
    execute(db, "DROP VIEW IF EXISTS temp.visible_dataset");
    if (!attached) {
        execute(db, "CREATE TEMP VIEW visible_dataset AS SELECT * FROM main.dataset");
        return;
    }
    execute(db, attachedDatasetViewSql().c_str());
}

} // namespace chart::feature_store_detail

namespace chart {

using namespace feature_store_detail;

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

} // namespace chart
