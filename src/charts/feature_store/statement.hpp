/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store.hpp"
#include "enc/feature_model_codec.hpp"
#include "enc/packed_geometry.hpp"
#include "sqlite/sqlite.hpp"
#include <array>
#include <bit>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace chart::feature_store_detail {

using sqlite::execute;
using sqlite::Transaction;

using feature_model_codec::invalidModel;
using feature_model_codec::View;

// Pack only canonical decimal primitive IDs. The prefix is part of the ID,
// independent of an optional or conflicting target layer.
inline constexpr auto primitives = [] {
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

inline std::optional<sqlite3_int64> primitiveId(std::string_view text) {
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
    ReadStatements();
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

sqlite3_int64 scalar(sqlite3* db, const char* sql);
std::size_t recordWorkspace(const Statement& row, std::size_t bytes, std::initializer_list<std::size_t> factors);
void checkStop(std::stop_token stop);

} // namespace chart::feature_store_detail
