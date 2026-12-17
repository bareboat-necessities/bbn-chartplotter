/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "portrayal/safety_edges.hpp"
#include "enc/feature_model_gdal.hpp"
#include "portrayal/enc.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace chart {
namespace {

// S-57 spatial record names for topological edges and their endpoint nodes.
constexpr int edge_record = 130;
constexpr int connected_node_record = 120;

enum EdgeRole : std::uint8_t {
    safe_depth = 1 << 0,
    unsafe_depth = 1 << 1,
    explicit_contour = 1 << 2,
    land_or_unsurveyed = 1 << 3,
    land_structure = 1 << 4,
    inland_water = 1 << 5,
    shared_depth = 1 << 6,
};

using EdgeRoles = std::unordered_map<int, std::uint8_t>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;

struct Coordinates {
    double longitude;
    double latitude;
};

using NodeIndex = std::unordered_map<int, Coordinates>;

void for_each_feature(OGRLayer* layer, const auto& visit) {
    if (!layer) return;
    layer->ResetReading();
    for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
         feature.reset(layer->GetNextFeature())) {
        visit(*feature);
    }
    layer->ResetReading();
}

int integer_field(const OGRFeature& feature, const char* field) {
    const auto index = feature.GetFieldIndex(field);
    return index >= 0 && feature.IsFieldSetAndNotNull(index) ? feature.GetFieldAsInteger(index) : 0;
}

std::span<const int> integer_list(const OGRFeature& feature, const char* field) {
    const auto index = feature.GetFieldIndex(field);
    if (index < 0) return {};
    int count{};
    const auto* values = feature.GetFieldAsIntegerList(index, &count);
    if (!values || count <= 0) return {};
    return {values, static_cast<std::size_t>(count)};
}

void for_each_edge_link(const OGRFeature& feature, const auto& visit) {
    const auto record_names = integer_list(feature, "NAME_RCNM");
    const auto record_ids = integer_list(feature, "NAME_RCID");
    if (record_names.size() != record_ids.size()) return;
    for (std::size_t i = 0; i < record_ids.size(); ++i) {
        if (record_names[i] == edge_record && record_ids[i] > 0) visit(record_ids[i]);
    }
}

double depth_minimum(const OGRFeature& feature) {
    const auto index = feature.GetFieldIndex("DRVAL1");
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) return -1;
    const auto value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) && value != s57_empty_number ? value : -1;
}

void mark_depth_areas(GDALDataset& dataset, double safety_contour, EdgeRoles& edges) {
    for (const auto* name : {"DEPARE", "DRGARE"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            if (integer_field(feature, "PRIM") != 3) return;
            const auto role = depth_minimum(feature) >= safety_contour ? safe_depth : unsafe_depth;
            for_each_edge_link(feature, [&](int id) {
                auto& adjacent = edges[id];
                if (adjacent & (safe_depth | unsafe_depth)) adjacent |= shared_depth;
                adjacent |= role;
            });
        });
    }
}

void mark_adjacent_features(GDALDataset& dataset, double safety_contour, EdgeRoles& edges) {
    const auto mark = [&](const OGRFeature& feature, std::uint8_t role) {
        for_each_edge_link(feature, [&](int id) {
            if (auto edge = edges.find(id); edge != edges.end()) edge->second |= role;
        });
    };
    for_each_feature(dataset.GetLayerByName("DEPCNT"), [&](const OGRFeature& feature) {
        const auto depth = feature.GetFieldIndex("VALDCO");
        if (depth >= 0 && feature.IsFieldSetAndNotNull(depth) &&
            feature.GetFieldAsDouble(depth) == safety_contour) {
            mark(feature, explicit_contour);
        }
    });
    for_each_feature(dataset.GetLayerByName("LNDARE"), [&](const OGRFeature& feature) {
        mark(feature, land_or_unsurveyed | land_structure);
    });
    for_each_feature(dataset.GetLayerByName("UNSARE"), [&](const OGRFeature& feature) {
        mark(feature, land_or_unsurveyed);
    });
    for (const auto* name : {"RIVERS", "LAKARE", "CANALS", "DOCARE", "LOKBSN"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            mark(feature, inland_water);
        });
    }
    for (const auto* name : {"GATCON", "CAUSWY"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            mark(feature, land_structure);
        });
    }
    for (const auto* name : {"SLCONS", "DAMCON"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            const auto index = feature.GetFieldIndex("WATLEV");
            const int water_level = index >= 0 && feature.IsFieldSetAndNotNull(index)
                ? feature.GetFieldAsInteger(index) : 0;
            if (water_level == 0 || water_level == 1 || water_level == 2 || water_level == 6 ||
                water_level == s57_empty_number) {
                mark(feature, land_structure);
            }
        });
    }
}

constexpr std::array<std::string_view, 18> topologySources{
    "DEPARE", "DRGARE", "DEPCNT", "LNDARE", "UNSARE", "RIVERS", "LAKARE", "CANALS", "DOCARE",
    "LOKBSN", "GATCON", "CAUSWY", "SLCONS", "DAMCON", "ConnectedNode", "IsolatedNode", "Edge", "M_NSYS"};

std::uint8_t adjacencyRole(std::string_view name, const OGRFeature& feature, double safety_contour) {
    if (name == "DEPARE" || name == "DRGARE") {
        if (integer_field(feature, "PRIM") != 3) return 0;
        return depth_minimum(feature) >= safety_contour ? safe_depth : unsafe_depth;
    }
    if (name == "DEPCNT") {
        const auto index = feature.GetFieldIndex("VALDCO");
        return index >= 0 && feature.IsFieldSetAndNotNull(index) &&
            feature.GetFieldAsDouble(index) == safety_contour ? explicit_contour : 0;
    }
    if (name == "LNDARE") return land_or_unsurveyed | land_structure;
    if (name == "UNSARE") return land_or_unsurveyed;
    if (name == "RIVERS" || name == "LAKARE" || name == "CANALS" || name == "DOCARE" || name == "LOKBSN") {
        return inland_water;
    }
    if (name == "GATCON" || name == "CAUSWY") return land_structure;
    if (name == "SLCONS" || name == "DAMCON") {
        const auto index = feature.GetFieldIndex("WATLEV");
        const int level = index >= 0 && feature.IsFieldSetAndNotNull(index) ? feature.GetFieldAsInteger(index) : 0;
        if (level == 0 || level == 1 || level == 2 || level == 6 || level == s57_empty_number) return land_structure;
    }
    return 0;
}

bool is_supplementary_boundary(std::uint8_t roles) {
    if (!(roles & safe_depth) || (roles & explicit_contour)) return false;
    if (roles & unsafe_depth) return true;
    if (roles & shared_depth) return false;
    constexpr auto unsafe_on_land = land_or_unsurveyed | land_structure;
    return (roles & unsafe_on_land) == unsafe_on_land && !(roles & inland_water);
}

NodeIndex connected_nodes(OGRLayer& layer) {
    NodeIndex nodes;
    for_each_feature(&layer, [&](const OGRFeature& feature) {
        const auto* geometry = feature.GetGeometryRef();
        const auto id = integer_field(feature, "RCID");
        if (!geometry || geometry->IsEmpty() || wkbFlatten(geometry->getGeometryType()) != wkbPoint || id <= 0) {
            return;
        }
        const auto* point = geometry->toPoint();
        if (std::isfinite(point->getX()) && std::isfinite(point->getY())) {
            nodes.emplace(id, Coordinates{point->getX(), point->getY()});
        }
    });
    return nodes;
}

void append_point(OGRLineString& line, double longitude, double latitude) {
    const auto last = line.getNumPoints() - 1;
    if (last < 0 || line.getX(last) != longitude || line.getY(last) != latitude) {
        line.addPoint(longitude, latitude);
    }
}

bool spatial_edge(const OGRFeature& feature, const NodeIndex& nodes, OGRLineString& line) {
    if (integer_field(feature, "NAME_RCNM_0") != connected_node_record ||
        integer_field(feature, "NAME_RCNM_1") != connected_node_record) {
        return false;
    }
    auto start = nodes.find(integer_field(feature, "NAME_RCID_0"));
    auto end = nodes.find(integer_field(feature, "NAME_RCID_1"));
    if (start == nodes.end() || end == nodes.end()) return false;
    if (integer_field(feature, "TOPI_0") == 2 && integer_field(feature, "TOPI_1") == 1) {
        std::swap(start, end);
    }
    const auto* geometry = feature.GetGeometryRef();
    append_point(line, start->second.longitude, start->second.latitude);
    if (geometry && !geometry->IsEmpty()) {
        if (wkbFlatten(geometry->getGeometryType()) != wkbLineString) return false;
        const auto* interior = geometry->toLineString();
        for (int i = 0; i < interior->getNumPoints(); ++i) {
            const auto x = interior->getX(i);
            const auto y = interior->getY(i);
            if (!std::isfinite(x) || !std::isfinite(y)) return false;
            append_point(line, x, y);
        }
    }
    append_point(line, end->second.longitude, end->second.latitude);
    return line.getNumPoints() >= 2;
}

bool approximate_edge(const OGRFeature& feature) {
    const auto quality = integer_field(feature, "QUAPOS");
    return (quality >= 2 && quality <= 9) || quality == 11;
}

class TopologyDatabase {
public:
    using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

    explicit TopologyDatabase(const std::filesystem::path& path) {
        sqlite3* database{};
        const auto status = sqlite3_open_v2(chart::platform::narrow(path).c_str(), &database, SQLITE_OPEN_CREATE | SQLITE_OPEN_READWRITE,
                                            nullptr);
        data_.reset(database);
        check(status);
        execute("PRAGMA cache_size=-512; PRAGMA temp_store=FILE; PRAGMA journal_mode=OFF;"
                "CREATE TABLE nodes(id INTEGER PRIMARY KEY, x REAL, y REAL);"
                "CREATE TABLE quality(id INTEGER PRIMARY KEY, value INTEGER);"
                "CREATE TABLE edges(ordinal INTEGER PRIMARY KEY, id INTEGER UNIQUE, start INTEGER, finish INTEGER,"
                " approximate INTEGER, geometry BLOB);"
                "CREATE TABLE roles(id INTEGER PRIMARY KEY, role INTEGER);"
                "CREATE TABLE buoyage(system INTEGER, west REAL, east REAL, south REAL, north REAL, geometry BLOB);"
                "CREATE TABLE sector_owners(range INTEGER, member TEXT, owner TEXT, PRIMARY KEY(range,member));");
    }

    void execute(const char* sql) const { check(sqlite3_exec(data_.get(), sql, nullptr, nullptr, nullptr)); }

    Statement prepare(const char* sql) const {
        sqlite3_stmt* statement{};
        check(sqlite3_prepare_v2(data_.get(), sql, -1, &statement, nullptr));
        return Statement(statement, sqlite3_finalize);
    }

    void bind(sqlite3_stmt* statement, int column, int value) const {
        check(sqlite3_bind_int(statement, column, value));
    }

    void bind(sqlite3_stmt* statement, int column, double value) const {
        check(sqlite3_bind_double(statement, column, value));
    }

    void bind(sqlite3_stmt* statement, int column, std::string_view value) const {
        check(sqlite3_bind_text64(statement, column, value.data(), value.size(), SQLITE_STATIC, SQLITE_UTF8));
    }

    void bind(sqlite3_stmt* statement, int column, const std::vector<std::uint8_t>& value) const {
        check(sqlite3_bind_blob64(statement, column, value.data(), value.size(), SQLITE_STATIC));
    }

    bool next(sqlite3_stmt* statement) const {
        const auto status = sqlite3_step(statement);
        if (status == SQLITE_DONE) return false;
        if (status == SQLITE_ROW) return true;
        check(status);
        return false;
    }

    void reset(sqlite3_stmt* statement) const {
        check(sqlite3_reset(statement));
        check(sqlite3_clear_bindings(statement));
    }

    void write(sqlite3_stmt* statement) const {
        static_cast<void>(next(statement));
        reset(statement);
    }

private:
    void check(int status) const {
        if (status != SQLITE_OK) {
            throw std::runtime_error(std::string("ENC topology workspace: ") +
                                     (data_ ? sqlite3_errmsg(data_.get()) : "cannot open"));
        }
    }

    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> data_{nullptr, sqlite3_close};
};

} // namespace

void for_each_safety_boundary(GDALDataset& dataset, double safety_contour,
                              const std::function<void(const OGRLineString&, bool dashed)>& emit) {
    auto* edge_layer = dataset.GetLayerByName("Edge");
    auto* node_layer = dataset.GetLayerByName("ConnectedNode");
    if (!edge_layer || !node_layer) return;

    EdgeRoles edges;
    mark_depth_areas(dataset, safety_contour, edges);
    if (edges.empty()) return;
    mark_adjacent_features(dataset, safety_contour, edges);
    std::erase_if(edges, [](const auto& edge) { return !is_supplementary_boundary(edge.second); });
    if (edges.empty()) return;

    const auto nodes = connected_nodes(*node_layer);
    for_each_feature(edge_layer, [&](const OGRFeature& feature) {
        if (edges.contains(integer_field(feature, "RCID"))) {
            OGRLineString line;
            if (spatial_edge(feature, nodes, line)) emit(line, approximate_edge(feature));
        }
    });
}

void for_each_approximate_edge(GDALDataset& dataset,
                               const std::function<void(int, const OGRLineString&)>& emit) {
    auto* edge_layer = dataset.GetLayerByName("Edge");
    auto* node_layer = dataset.GetLayerByName("ConnectedNode");
    if (!edge_layer || !node_layer) return;

    std::optional<NodeIndex> nodes;
    for_each_feature(edge_layer, [&](const OGRFeature& feature) {
        if (!approximate_edge(feature)) return;
        if (!nodes) nodes = connected_nodes(*node_layer);
        OGRLineString line;
        if (spatial_edge(feature, *nodes, line)) emit(integer_field(feature, "RCID"), line);
    });
}

struct EncTopology::Impl {
    explicit Impl(const std::filesystem::path& path)
        : database(path), node(database.prepare("SELECT value FROM quality WHERE id=?")),
          edge(database.prepare("SELECT n1.x,n1.y,n2.x,n2.y,geometry FROM edges"
                                " JOIN nodes n1 ON n1.id=start JOIN nodes n2 ON n2.id=finish"
                                " WHERE edges.id=? AND approximate")),
          boundaries(database.prepare("SELECT n1.x,n1.y,n2.x,n2.y,geometry,approximate,role FROM edges"
                                      " JOIN nodes n1 ON n1.id=start JOIN nodes n2 ON n2.id=finish"
                                      " JOIN roles ON roles.id=edges.id ORDER BY ordinal")),
          storeOwner(database.prepare("INSERT INTO sector_owners VALUES(?, ?, ?) ON CONFLICT(range,member)"
                                      " DO UPDATE SET owner=CASE WHEN owner=excluded.owner THEN owner ELSE '' END")),
          readOwner(database.prepare("SELECT owner FROM sector_owners WHERE range=? AND member=?")),
          buoyage(database.prepare("SELECT system, geometry FROM buoyage WHERE ? BETWEEN west AND east"
                                   " AND ? BETWEEN south AND north ORDER BY rowid")) {}

    static bool readLine(sqlite3_stmt* statement, OGRLineString& line) {
        append_point(line, sqlite3_column_double(statement, 0), sqlite3_column_double(statement, 1));
        if (const auto size = sqlite3_column_bytes(statement, 4); size != 0) {
            OGRGeometry* decoded{};
            if (OGRGeometryFactory::createFromWkb(sqlite3_column_blob(statement, 4), nullptr, &decoded, size,
                                                 wkbVariantIso) != OGRERR_NONE) {
                throw std::runtime_error("Invalid staged ENC edge geometry");
            }
            const std::unique_ptr<OGRGeometry> geometry(decoded);
            if (wkbFlatten(geometry->getGeometryType()) != wkbLineString) return false;
            const auto& interior = *geometry->toLineString();
            for (int i = 0; i < interior.getNumPoints(); ++i) {
                const auto x = interior.getX(i), y = interior.getY(i);
                if (!std::isfinite(x) || !std::isfinite(y)) return false;
                append_point(line, x, y);
            }
        }
        append_point(line, sqlite3_column_double(statement, 2), sqlite3_column_double(statement, 3));
        return line.getNumPoints() >= 2;
    }

    TopologyDatabase database;
    TopologyDatabase::Statement node, edge, boundaries, storeOwner, readOwner, buoyage;
    std::size_t buoyageCount{};
};

EncTopology::EncTopology(const ChartRecordSource& records, const std::filesystem::path& workspace,
                         double safety_contour, std::stop_token stop)
    : data_(std::make_unique<Impl>(workspace / "enc-topology.sqlite")) {
    auto& database = data_->database;
    auto insertNode = database.prepare("INSERT OR IGNORE INTO nodes VALUES(?, ?, ?)");
    auto insertQuality = database.prepare("INSERT OR IGNORE INTO quality VALUES(?, ?)");
    auto insertEdge = database.prepare("INSERT OR IGNORE INTO edges(id,start,finish,approximate,geometry)"
                                       " VALUES(?, ?, ?, ?, ?)");
    auto insertRole = database.prepare("INSERT INTO roles VALUES(?, ?) ON CONFLICT(id) DO UPDATE SET role="
                                       " role|excluded.role|CASE WHEN (role&3)!=0 AND (excluded.role&3)!=0 THEN 64 ELSE 0 END");
    auto insertBuoyage = database.prepare("INSERT INTO buoyage VALUES(?, ?, ?, ?, ?, ?)");
    database.execute("BEGIN");
    // Topology reads NAME_RCID and NAME_RCNM from the original attributes.
    records.replaySourceTypes(topologySources, ChartRecordLinks::optional, [&](const ChartFeature& record, std::size_t) {
        if (stop.stop_requested()) throw std::runtime_error("ENC topology indexing canceled");
        const std::string_view name = record.sourceType;
        const auto feature = makePortrayalRecord(record, EncStandard::s57);
        const auto id = integer_field(*feature, "RCID");
        if (name == "ConnectedNode") {
            const auto* geometry = feature->GetGeometryRef();
            if (!geometry || geometry->IsEmpty() || wkbFlatten(geometry->getGeometryType()) != wkbPoint || id <= 0) return;
            const auto& point = *geometry->toPoint();
            if (!std::isfinite(point.getX()) || !std::isfinite(point.getY())) return;
            database.bind(insertNode.get(), 1, id);
            database.bind(insertNode.get(), 2, point.getX());
            database.bind(insertNode.get(), 3, point.getY());
            database.write(insertNode.get());
        } else if (name == "IsolatedNode") {
            const auto quality = integer_field(*feature, "QUAPOS");
            if (quality < 1 || quality > 11) return;
            database.bind(insertQuality.get(), 1, id);
            database.bind(insertQuality.get(), 2, quality);
            database.write(insertQuality.get());
        } else if (name == "Edge") {
            if (integer_field(*feature, "NAME_RCNM_0") != connected_node_record ||
                integer_field(*feature, "NAME_RCNM_1") != connected_node_record) return;
            auto start = integer_field(*feature, "NAME_RCID_0");
            auto end = integer_field(*feature, "NAME_RCID_1");
            if (integer_field(*feature, "TOPI_0") == 2 && integer_field(*feature, "TOPI_1") == 1) {
                std::swap(start, end);
            }
            database.bind(insertEdge.get(), 1, id);
            database.bind(insertEdge.get(), 2, start);
            database.bind(insertEdge.get(), 3, end);
            database.bind(insertEdge.get(), 4, approximate_edge(*feature) ? 1 : 0);
            database.bind(insertEdge.get(), 5, record.geometry);
            database.write(insertEdge.get());
        } else if (name == "M_NSYS") {
            ++data_->buoyageCount;
            const auto* geometry = feature->GetGeometryRef();
            if (!geometry || geometry->IsEmpty() || geometry->getDimension() != 2) return;
            OGREnvelope extent;
            geometry->getEnvelope(&extent);
            database.bind(insertBuoyage.get(), 1, integer_field(*feature, "MARSYS"));
            database.bind(insertBuoyage.get(), 2, extent.MinX);
            database.bind(insertBuoyage.get(), 3, extent.MaxX);
            database.bind(insertBuoyage.get(), 4, extent.MinY);
            database.bind(insertBuoyage.get(), 5, extent.MaxY);
            database.bind(insertBuoyage.get(), 6, record.geometry);
            database.write(insertBuoyage.get());
        } else if (const auto role = adjacencyRole(name, *feature, safety_contour)) {
            for_each_edge_link(*feature, [&](int edge) {
                database.bind(insertRole.get(), 1, edge);
                database.bind(insertRole.get(), 2, role);
                database.write(insertRole.get());
            });
        }
    }, stop);
    database.execute("COMMIT");
}

EncTopology::~EncTopology() = default;

std::uint8_t EncTopology::nodeQuality(int node) const {
    auto* statement = data_->node.get();
    data_->database.bind(statement, 1, node);
    const auto quality = data_->database.next(statement) ? sqlite3_column_int(statement, 0) : 0;
    data_->database.reset(statement);
    return static_cast<std::uint8_t>(quality);
}

void EncTopology::approximateEdge(int edge, const std::function<void(const OGRLineString&)>& emit) const {
    auto* statement = data_->edge.get();
    data_->database.bind(statement, 1, edge);
    OGRLineString line;
    const bool available = data_->database.next(statement) && Impl::readLine(statement, line);
    data_->database.reset(statement);
    if (available) emit(line);
}

void EncTopology::safetyBoundaries(const std::function<void(const OGRLineString&, bool)>& emit,
                                   std::stop_token stop) const {
    auto* statement = data_->boundaries.get();
    while (data_->database.next(statement)) {
        if (stop.stop_requested()) throw std::runtime_error("ENC safety contour canceled");
        if (!is_supplementary_boundary(sqlite3_column_int(statement, 6))) continue;
        OGRLineString line;
        if (Impl::readLine(statement, line)) emit(line, sqlite3_column_int(statement, 5) != 0);
    }
    data_->database.reset(statement);
}

void EncTopology::beginSectorOwners() { data_->database.execute("BEGIN"); }

void EncTopology::addSectorOwner(bool range, std::string_view member, std::string_view owner) {
    auto* statement = data_->storeOwner.get();
    data_->database.bind(statement, 1, range ? 1 : 0);
    data_->database.bind(statement, 2, member);
    data_->database.bind(statement, 3, owner);
    data_->database.write(statement);
}

void EncTopology::finishSectorOwners() { data_->database.execute("COMMIT"); }

std::optional<std::string> EncTopology::sectorOwner(bool range, std::string_view member) const {
    if (member.empty()) return {};
    auto* statement = data_->readOwner.get();
    data_->database.bind(statement, 1, range ? 1 : 0);
    data_->database.bind(statement, 2, member);
    std::optional<std::string> result;
    if (data_->database.next(statement)) {
        result.emplace(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)),
                       sqlite3_column_bytes(statement, 0));
    }
    data_->database.reset(statement);
    return result;
}

std::size_t EncTopology::buoyageAreaCount() const { return data_->buoyageCount; }

std::optional<int> EncTopology::buoyageSystem(const OGRPoint& point) const {
    auto* statement = data_->buoyage.get();
    data_->database.bind(statement, 1, point.getX());
    data_->database.bind(statement, 2, point.getY());
    std::optional<int> system;
    while (data_->database.next(statement)) {
        OGRGeometry* decoded{};
        const auto* bytes = sqlite3_column_blob(statement, 1);
        const auto size = sqlite3_column_bytes(statement, 1);
        if (OGRGeometryFactory::createFromWkb(bytes, nullptr, &decoded, size, wkbVariantIso) != OGRERR_NONE) {
            throw std::runtime_error("Invalid staged ENC buoyage geometry");
        }
        const std::unique_ptr<OGRGeometry> area(decoded);
        if (!area->Intersects(&point)) continue;
        const auto category = sqlite3_column_int(statement, 0);
        if (system && *system != category) {
            system.reset();
            break;
        }
        system = category;
    }
    data_->database.reset(statement);
    return system;
}

} // namespace chart
