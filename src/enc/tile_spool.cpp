/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "enc/tile_spool.hpp"
#include "cache/cache_file.hpp"

#include <fcntl.h>
#include "sqlite/sqlite.hpp"
#ifndef _WIN32
#include <unistd.h>
#endif
#include <zstd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>

namespace chart {
namespace {

using Database = sqlite::Connection;
using Statement = sqlite::Prepared;

constexpr std::size_t maxFrameVertices = 6144;
static_assert(maxFrameVertices % 3 == 0);

void check(int actual, int expected, sqlite3* database) {
    if (actual == expected) return;
    throw std::runtime_error(std::string("ENC tile staging: ") + sqlite3_errmsg(database));
}

Database open(const std::filesystem::path& path) {
    return sqlite::open(chart::platform::narrow(path).c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_PRIVATECACHE, "Open ENC tile staging");
}

Statement prepare(sqlite3* database, const std::string& sql) {
    return sqlite::prepare(database, sql.c_str());
}

void execute(sqlite3* database, const std::string& sql) {
    sqlite::execute(database, sql.c_str());
}

template <typename T>
void bindBytes(sqlite3_stmt* statement, int index, std::span<const T> values) {
    static_assert(std::is_trivially_copyable_v<T>);
    const auto result = values.empty() ? sqlite3_bind_zeroblob(statement, index, 0) :
        sqlite3_bind_blob64(statement, index, values.data(), values.size_bytes(), SQLITE_STATIC);
    check(result, SQLITE_OK, sqlite3_db_handle(statement));
}

template <typename T>
void copyBytes(sqlite3_stmt* statement, int column, std::span<T> values) {
    const auto* blob = sqlite3_column_blob(statement, column);
    if (values.empty()) return;
    if (!blob || values.size_bytes() != static_cast<std::size_t>(sqlite3_column_bytes(statement, column))) {
        throw std::runtime_error("Invalid staged ENC tile");
    }
    std::memcpy(values.data(), blob, values.size_bytes());
}

template <typename T>
chart::platform::IoVec payloadBytes(std::span<T> values) {
    static_assert(std::is_trivially_copyable_v<T>);
    // writev uses the same chart::platform::IoVec type as preadv but only reads these buffers.
    return {const_cast<std::remove_const_t<T>*>(values.data()), values.size_bytes()};
}

template <typename T>
chart::platform::IoVec resizePayload(std::vector<T>& values, sqlite3_int64 count, std::size_t& remaining) {
    if (count < 0 || static_cast<std::uint64_t>(count) > remaining / sizeof(T)) {
        throw std::runtime_error("Invalid staged ENC tile payload size");
    }
    values.resize(static_cast<std::size_t>(count));
    const auto bytes = payloadBytes(std::span(values));
    remaining -= bytes.iov_len;
    return bytes;
}

template <typename Transfer>
void transferPayload(std::span<chart::platform::IoVec> buffers, const Transfer& transfer) {
    while (!buffers.empty()) {
        const auto count = transfer(buffers.data(), static_cast<int>(buffers.size()));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) throw std::system_error(errno, std::generic_category(), "Transfer staged ENC tile payload");
        if (count == 0) throw std::runtime_error("Incomplete staged ENC tile payload");
        auto remaining = static_cast<std::size_t>(count);
        while (!buffers.empty() && remaining >= buffers.front().iov_len) {
            remaining -= buffers.front().iov_len;
            buffers = buffers.subspan(1);
        }
        if (!buffers.empty()) {
            auto& next = buffers.front();
            next.iov_base = static_cast<char*>(next.iov_base) + remaining;
            next.iov_len -= remaining;
        }
    }
}

// Keep large geometry out of SQLite overflow pages. The index stores offsets
// into a bounded prefix and a private spill file. Each chunk lives wholly
// in one or the other, so paint-order replay never has to join fragments.
class TilePayload {
public:
    TilePayload(const std::filesystem::path& path, std::size_t extraBytes)
        : capacity(128 * 1024 + extraBytes), path_(path) {}
    ~TilePayload() { if (file_ >= 0) chart::platform::close(file_); }
    TilePayload(const TilePayload&) = delete;
    TilePayload& operator=(const TilePayload&) = delete;

    std::pair<chart::platform::Offset, std::size_t> append(const Tile& tile) {
        std::array buffers{payloadBytes(std::span(tile.vertices.expanded())), payloadBytes(std::span(tile.reliefRanges)),
                           payloadBytes(std::span(tile.layoutRanges)), payloadBytes(std::span(tile.featureRanges)),
                           payloadBytes(std::span(tile.visibilityControllers))};
        std::size_t bytes{};
        const auto available = static_cast<std::uint64_t>(std::numeric_limits<chart::platform::Offset>::max() - size_);
        for (const auto& buffer : buffers) {
            if (buffer.iov_len > available - bytes || buffer.iov_len > std::numeric_limits<std::size_t>::max() - bytes) {
                throw std::runtime_error("Staged ENC tile payload exceeds the file size limit");
            }
            bytes += buffer.iov_len;
        }
        // Keep small cells uncompressed. Once a quarter of a bulk buffer is
        // used, compress large chunks while they can still fit in memory.
        // A zero stored length denotes an uncompressed chunk.
        largestChunk_ = std::max(largestChunk_, bytes);
        std::size_t stored{};
        auto& vertices = buffers.front();
        const bool dense = capacity > 128 * 1024 && used_ >= capacity / 4;
        if ((dense || staging_ || bytes > capacity - used_) && vertices.iov_len >= 2048 &&
            vertices.iov_len <= maxVertexBytes) {
            if (!encoder_) encoder_.reset(ZSTD_createCCtx());
            if (!encoder_) throw std::runtime_error("Cannot allocate tile spool encoder");
            packed_.resize(vertices.iov_len);
            const auto count = ZSTD_compressCCtx(encoder_.get(), packed_.data(), packed_.size(),
                                                 vertices.iov_base, vertices.iov_len, -3);
            if (!ZSTD_isError(count) && count < vertices.iov_len) {
                stored = count;
                bytes -= vertices.iov_len - count;
                vertices = {packed_.data(), count};
            }
        }
        if (!staging_ && bytes <= capacity - used_) {
            for (const auto& buffer : buffers) {
                if (buffer.iov_len) std::memcpy(prefix_.get() + used_, buffer.iov_base, buffer.iov_len);
                used_ += buffer.iov_len;
            }
        } else {
            if (!staging_) {
                staging_.emplace(path_);
                file_ = chart::platform::open(staging_->path(), O_RDWR | O_CLOEXEC);
                if (file_ < 0) throw std::system_error(errno, std::generic_category(), "Open staged ENC tile payload");
            }
            transferPayload(buffers, [&](const chart::platform::IoVec* parts, int count) {
                return chart::platform::writev(file_, parts, count);
            });
        }
        const auto offset = size_;
        size_ += static_cast<chart::platform::Offset>(bytes);
        return {offset, stored};
    }

    void read(sqlite3_stmt* row, Tile& tile) {
        const auto offset = sqlite3_column_int64(row, 6);
        if (offset < 0 || offset >= size_) throw std::runtime_error("Invalid staged ENC tile payload offset");
        const auto stored = sqlite3_column_int64(row, 14);
        if (stored < 0 || stored > static_cast<sqlite3_int64>(maxVertexBytes)) {
            throw std::runtime_error("Invalid compressed tile length");
        }
        auto remaining = stored ? largestChunk_ :
            static_cast<std::size_t>(std::min<std::uint64_t>(largestChunk_, size_ - offset));
        std::array buffers{resizePayload(tile.vertices.expanded(), sqlite3_column_int64(row, 7), remaining),
                           resizePayload(tile.reliefRanges, sqlite3_column_int64(row, 8), remaining),
                           resizePayload(tile.layoutRanges, sqlite3_column_int64(row, 9), remaining),
                           resizePayload(tile.featureRanges, sqlite3_column_int64(row, 10), remaining),
                           resizePayload(tile.visibilityControllers, sqlite3_column_int64(row, 11), remaining)};
        if (tile.vertices.empty() || tile.vertices.size() % 3 != 0) {
            throw std::runtime_error("Invalid staged ENC triangle count");
        }
        const auto vertices = buffers.front();
        if (stored) {
            if (static_cast<std::uint64_t>(stored) >= vertices.iov_len || vertices.iov_len > maxVertexBytes) {
                throw std::runtime_error("Invalid compressed tile length");
            }
            packed_.resize(static_cast<std::size_t>(stored));
            buffers.front() = {packed_.data(), packed_.size()};
        }
        readBuffers(buffers, offset);
        if (stored) {
            const auto count = ZSTD_decompress(vertices.iov_base, vertices.iov_len, packed_.data(), packed_.size());
            if (ZSTD_isError(count) || count != vertices.iov_len) {
                throw std::runtime_error("Invalid compressed tile vertices");
            }
        }
    }

private:
    void readBuffers(std::span<chart::platform::IoVec> buffers, sqlite3_int64 offset) const {
        if (offset < static_cast<sqlite3_int64>(used_)) {
            auto pos = static_cast<std::size_t>(offset);
            for (const auto& buffer : buffers) {
                if (buffer.iov_len > used_ - pos) throw std::runtime_error("Truncated staged ENC tile");
                if (buffer.iov_len) std::memcpy(buffer.iov_base, prefix_.get() + pos, buffer.iov_len);
                pos += buffer.iov_len;
            }
            return;
        }
        auto position = static_cast<chart::platform::Offset>(offset) - static_cast<chart::platform::Offset>(used_);
        transferPayload(buffers, [&](const chart::platform::IoVec* parts, int count) {
            const auto read = chart::platform::preadv(file_, parts, count, position);
            if (read > 0) position += read;
            return read;
        });
    }

    static constexpr std::size_t maxVertexBytes = maxFrameVertices * sizeof(Vertex);
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> encoder_{nullptr, ZSTD_freeCCtx};
    std::vector<char> packed_;
    const std::size_t capacity;
    std::unique_ptr<char[]> prefix_ = std::make_unique_for_overwrite<char[]>(capacity);
    std::size_t used_{};
    std::filesystem::path path_;
    std::optional<StagedFile> staging_;
    int file_{-1};
    chart::platform::Offset size_{};
    std::size_t largestChunk_{};
};

template <typename Range, typename Remap = std::identity>
void appendRanges(std::vector<Range>& output, const std::vector<Range>& ranges, std::size_t offset,
                  std::size_t count, std::size_t frameOffset, const Remap& remap = {}) {
    const auto endVertex = offset + count;
    const auto rangeEnd = [](const Range& range) { return std::size_t{range.firstVertex} + range.vertexCount; };
    auto range = std::ranges::upper_bound(ranges, offset, {}, rangeEnd);
    for (; range != ranges.end() && range->firstVertex < endVertex; ++range) {
        const auto first = std::max(offset, std::size_t{range->firstVertex});
        auto part = *range;
        part.firstVertex = static_cast<std::uint32_t>(frameOffset + first - offset);
        part.vertexCount = static_cast<std::uint32_t>(std::min(endVertex, rangeEnd(*range)) - first);
        static_cast<void>(remap(part));
        output.push_back(part);
    }
}

void appendGeometry(Tile& frame, const Tile& chunk, std::size_t offset, std::size_t count) {
    const auto frameOffset = frame.vertices.size();
    const auto vertices = std::span(chunk.vertices.expanded()).subspan(offset, count);
    frame.vertices.expanded().insert(frame.vertices.expanded().end(), vertices.begin(), vertices.end());
    frame.bounds.merge(chunk.bounds);
    appendRanges(frame.reliefRanges, chunk.reliefRanges, offset, count, frameOffset);
    appendRanges(frame.layoutRanges, chunk.layoutRanges, offset, count, frameOffset, [&](LayoutRange& range) {
        if (range.kind == LayoutKind::geometry && range.group) {
            range.group = frame.retainGeometryController(chunk.visibilityControllers.at(range.group - 1));
        }
    });
    appendRanges(frame.featureRanges, chunk.featureRanges, offset, count, frameOffset);
}

} // namespace

struct TileSpool::Impl {
    static constexpr std::string_view nativeKeys = "paint,cutoff,layer,unit,x,y,sequence";
    static constexpr std::string_view basicKeys = "paint,cutoff,x,y,layer,unit,sequence";

    Impl(const std::filesystem::path& directory, bool basicOrder, std::size_t extraBytes)
        : staging(directory / "tiles.sqlite"), database(open(staging.path())), payload(directory / "tile-payload", extraBytes),
          keys(basicOrder ? basicKeys : nativeKeys) {
        // This private scratch store never becomes part of a published generation.
        // A small spillable page cache keeps its RAM use independent of the cell.
        execute(database.get(), "PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF; "
                                "PRAGMA cache_size=-512; PRAGMA cache_spill=ON; PRAGMA mmap_size=0;"
                                "BEGIN;CREATE TABLE tiles (paint INTEGER, cutoff REAL, layer INTEGER, unit INTEGER,"
                                " x INTEGER, y INTEGER, sequence INTEGER, origin BLOB, bounds BLOB,"
                               " offset INTEGER, vertices INTEGER, relief INTEGER, layout INTEGER, features INTEGER,"
                               " controllers INTEGER, packed INTEGER,"
                                " PRIMARY KEY (" + keys + ")) WITHOUT ROWID;");
        insert = prepare(database.get(),
                         "INSERT INTO tiles VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16)");
    }

    StagedFile staging;
    Database database;
    TilePayload payload;
    std::string keys;
    Statement insert{nullptr, sqlite3_finalize};
    std::int64_t sequence{};
};

TileSpool::TileSpool(const std::filesystem::path& directory, bool basicOrder, std::size_t extraBytes)
    : impl_(std::make_unique<Impl>(directory, basicOrder, extraBytes)) {}

TileSpool::~TileSpool() = default;

void TileSpool::append(const Tile& tile, std::int64_t x, std::int64_t y) {
    if (tile.vertices.empty()) return;
    auto* const statement = impl_->insert.get();
    auto* const database = impl_->database.get();
    const auto integer = [&](int index, auto value) {
        check(sqlite3_bind_int64(statement, index, static_cast<sqlite3_int64>(value)), SQLITE_OK, database);
    };
    integer(1, tile.order);
    check(sqlite3_bind_double(statement, 2, tile.maxMetersPerPixel), SQLITE_OK, database);
    integer(3, tile.layer);
    integer(4, tile.soundingUnit);
    integer(5, x);
    integer(6, y);
    integer(7, impl_->sequence++);
    bindBytes(statement, 8, std::span(&tile.origin, 1));
    bindBytes(statement, 9, std::span(&tile.bounds, 1));
    const auto [offset, packed] = impl_->payload.append(tile);
    integer(10, offset);
    integer(11, tile.vertices.size());
    integer(12, tile.reliefRanges.size());
    integer(13, tile.layoutRanges.size());
    integer(14, tile.featureRanges.size());
    integer(15, tile.visibilityControllers.size());
    integer(16, packed);
    const auto status = sqlite3_step(statement);
    sqlite3_reset(statement);
    sqlite3_clear_bindings(statement);
    check(status, SQLITE_DONE, database);
}

void TileSpool::replay(const TileSink& sink, std::stop_token stop) {
    auto* const database = impl_->database.get();
    // Replay on the writer connection without flushing a disposable index.
    const auto selected = prepare(database, "SELECT paint,cutoff,layer,unit,origin,bounds,offset,vertices,relief,layout,"
                                            "features,controllers,x,y,packed FROM tiles ORDER BY " + impl_->keys);
    using Key = std::tuple<std::uint32_t, float, ChartLayer, SoundingUnit, Point, std::int64_t, std::int64_t>;
    std::optional<Key> active;
    Tile frame;
    Tile tile;
    frame.vertices.reserve(maxFrameVertices);
    const auto flush = [&] {
        if (frame.vertices.empty()) return;
        sink(frame);
        frame.bounds = {};
        frame.vertices.clear();
        frame.reliefRanges.clear();
        frame.layoutRanges.clear();
        frame.featureRanges.clear();
        frame.visibilityControllers.clear();
    };
    for (;;) {
        if (stop.stop_requested()) throw std::runtime_error("ENC tile staging canceled");
        auto* const row = selected.get();
        const auto status = sqlite3_step(row);
        if (status == SQLITE_DONE) break;
        check(status, SQLITE_ROW, database);
        tile.order = static_cast<std::uint32_t>(sqlite3_column_int64(row, 0));
        tile.maxMetersPerPixel = static_cast<float>(sqlite3_column_double(row, 1));
        tile.layer = static_cast<ChartLayer>(sqlite3_column_int(row, 2));
        tile.soundingUnit = static_cast<SoundingUnit>(sqlite3_column_int(row, 3));
        copyBytes(row, 4, std::span(&tile.origin, 1));
        copyBytes(row, 5, std::span(&tile.bounds, 1));
        impl_->payload.read(row, tile);
        const Key key{tile.order, tile.maxMetersPerPixel, tile.layer, tile.soundingUnit, tile.origin,
                      sqlite3_column_int64(row, 12), sqlite3_column_int64(row, 13)};
        if (active != key) {
            flush();
            frame.order = tile.order;
            frame.maxMetersPerPixel = tile.maxMetersPerPixel;
            frame.layer = tile.layer;
            frame.soundingUnit = tile.soundingUnit;
            frame.origin = tile.origin;
            active = key;
        }
        for (std::size_t offset = 0; offset < tile.vertices.size();) {
            const auto count = std::min(maxFrameVertices - frame.vertices.size(), tile.vertices.size() - offset);
            appendGeometry(frame, tile, offset, count);
            offset += count;
            if (frame.vertices.size() == maxFrameVertices) flush();
        }
    }
    flush();
}

} // namespace chart
