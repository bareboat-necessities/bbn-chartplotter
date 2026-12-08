#include "charts/cache.hpp"
#include "core/navigation.hpp"
#include "noaa/noaa_cell.hpp"
#include "util/cache_file.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#include <zlib.h>

#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <locale>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>

namespace chart {
namespace {

namespace fs = std::filesystem;

// Advance the little-endian format signature whenever this layout changes.
// Version 5 stores the chart as one zstd frame, with each tile's distinct
// vertices listed once and plain solid vertices reduced to position and colour.
// Version 4 has the layout of version 3 with an XXH64 trailer instead of CRC-32.
constexpr std::array<char, 8> compactMagic{'E', 'N', 'C', 'M', 'E', 'S', 'H', '5'};
constexpr std::array<char, 8> cacheMagic{'E', 'N', 'C', 'M', 'E', 'S', 'H', '4'};
constexpr std::array<char, 8> crcCacheMagic{'E', 'N', 'C', 'M', 'E', 'S', 'H', '3'};
constexpr std::array<char, 8> previousCacheMagic{'E', 'N', 'C', 'M', 'E', 'S', 'H', '2'};
constexpr std::size_t maxCacheBytes = 512ULL * 1024 * 1024;
constexpr std::size_t maxNameBytes = 1024;
constexpr std::size_t maxTiles = 250'000;
constexpr auto sessionMagic = "NOAA-INTERACTIVE-VIEW-2";
constexpr auto previousSessionMagic = "NOAA-INTERACTIVE-VIEW-1";

static_assert(std::endian::native == std::endian::little);
static_assert(std::numeric_limits<double>::is_iec559 && std::numeric_limits<float>::is_iec559);
static_assert(sizeof(Bounds) == 32 && sizeof(Point) == 16);
static_assert(std::is_trivially_copyable_v<Vertex>);

struct ChartHeader {
    Bounds bounds;
    std::uint32_t compilationScale;
    std::uint32_t usageBand;
    std::uint32_t nameBytes;
    std::uint32_t tileCount;
};
static_assert(sizeof(ChartHeader) == 48);

struct TileHeader {
    Point origin;
    Bounds bounds;
    std::uint64_t vertexCount;
    std::uint32_t order;
    float maxMetersPerPixel;
};
static_assert(sizeof(TileHeader) == 64);

struct ReliefRangeHeader {
    std::uint32_t kind;
    std::uint32_t firstVertex;
    std::uint32_t vertexCount;
};
static_assert(sizeof(ReliefRangeHeader) == 12);

// Reads the earlier formats from a file already in memory.
class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {
        if (bytes.size() < cacheMagic.size() + sizeof(ChartHeader) + sizeof(std::uint32_t)) {
            throw std::runtime_error("Invalid ENC render cache size");
        }
    }

    // The signature selects the checksum, which also covers the signature.
    std::array<char, 8> format() {
        std::array<char, 8> magic{};
        readRaw(magic.data(), magic.size());
        xxh64_ = magic == cacheMagic;
        trailer_ = xxh64_ ? sizeof(std::uint64_t) : sizeof(std::uint32_t);
        checksum(magic.data(), magic.size());
        return magic;
    }

    void read(void* data, std::size_t size) {
        readRaw(data, size);
        checksum(data, size);
    }

    template<typename T>
    T read() {
        static_assert(std::is_trivially_copyable_v<T>);
        T value{};
        read(&value, sizeof(value));
        return value;
    }

    [[nodiscard]] std::size_t payloadRemaining() const {
        return bytes_.size() >= trailer_ ? bytes_.size() - trailer_ : 0;
    }

    void finish() {
        bool matches{};
        if (xxh64_) {
            std::uint64_t expected{};
            readRaw(&expected, sizeof(expected));
            matches = expected == xxh64.value();
        } else {
            std::uint32_t expected{};
            readRaw(&expected, sizeof(expected));
            matches = expected == crc_;
        }
        if (!bytes_.empty() || !matches) {
            throw std::runtime_error("ENC render cache checksum or length mismatch");
        }
    }

    // Vertices are checked when written; version 4 files are trusted after their checksum.
    [[nodiscard]] bool validatedOnWrite() const { return xxh64_; }

private:
    void checksum(const void* data, std::size_t size) {
        if (xxh64_) {
            xxh64.add(data, size);
        } else {
            crc_ = crc32_z(crc_, static_cast<const Bytef*>(data), size);
        }
    }

    void readRaw(void* data, std::size_t size) {
        if (size > bytes_.size()) throw std::runtime_error("Truncated ENC render cache");
        if (size != 0) std::memcpy(data, bytes_.data(), size);
        bytes_ = bytes_.subspan(size);
    }

    std::span<const std::uint8_t> bytes_;
    std::size_t trailer_{sizeof(std::uint64_t)};
    bool xxh64_{true};
    Xxh64 xxh64;
    uLong crc_{crc32(0, Z_NULL, 0)};
};

bool validHeader(const ChartHeader& header) {
    return header.bounds.valid() && header.usageBand <= 6 && header.nameBytes > 0 &&
           header.nameBytes <= maxNameBytes && header.tileCount > 0 && header.tileCount <= maxTiles;
}

bool validTile(const TileHeader& tile) {
    return tile.bounds.valid() && std::isfinite(tile.origin.x) && std::isfinite(tile.origin.y) &&
           std::isfinite(tile.maxMetersPerPixel) && tile.maxMetersPerPixel >= 0 &&
           tile.vertexCount > 0 && tile.vertexCount % 3 == 0;
}

bool validVertices(std::span<const Vertex> vertices) {
    const auto validVertex = [](const Vertex& vertex) {
        if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.offsetX) ||
            !std::isfinite(vertex.offsetY) || !std::isfinite(vertex.offsetScale)) {
            return false;
        }
        return (vertex.u == -1 && vertex.v == 0) ||
               (vertex.u >= 0 && vertex.u <= 1 && vertex.v >= 0 && vertex.v <= 1);
    };
    for (std::size_t index = 0; index < vertices.size(); index += 3) {
        const auto triangle = vertices.subspan(index, 3);
        const bool textured = triangle.front().u >= 0;
        if (!std::ranges::all_of(triangle, [&](const Vertex& vertex) {
                return (vertex.u >= 0) == textured && validVertex(vertex);
            })) {
            return false;
        }
    }
    return true;
}

bool validReliefKind(std::uint32_t kind) {
    return kind == static_cast<std::uint32_t>(ReliefKind::area) ||
           kind == static_cast<std::uint32_t>(ReliefKind::geographicLabel) ||
           kind == static_cast<std::uint32_t>(ReliefKind::buoy);
}

bool validReliefRanges(const Tile& tile) {
    std::size_t end = 0;
    for (const auto& range : tile.reliefRanges) {
        if (!validReliefKind(static_cast<std::uint32_t>(range.kind))) return false;
        if (range.firstVertex < end || range.firstVertex % 3 || range.firstVertex > tile.vertices.size() ||
            range.vertexCount == 0 || range.vertexCount % 3 ||
            range.vertexCount > tile.vertices.size() - range.firstVertex) return false;
        end = static_cast<std::size_t>(range.firstVertex) + range.vertexCount;
        if (range.kind != ReliefKind::area) {
            const auto vertices = std::span(tile.vertices).subspan(range.firstVertex, range.vertexCount);
            const auto& anchor = vertices.front();
            if (!std::ranges::all_of(vertices, [&](const Vertex& vertex) {
                    return vertex.x == anchor.x && vertex.y == anchor.y;
                })) return false;
        }
    }
    return true;
}

void readReliefRanges(Reader& reader, Tile& tile) {
    const auto count = reader.read<std::uint32_t>();
    if (count > tile.vertices.size() / 3 || count > reader.payloadRemaining() / sizeof(ReliefRangeHeader)) {
        throw std::runtime_error("Invalid ENC relief range count");
    }
    tile.reliefRanges.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto range = reader.read<ReliefRangeHeader>();
        if (!validReliefKind(range.kind)) {
            throw std::runtime_error("Invalid ENC relief feature kind");
        }
        tile.reliefRanges.push_back({static_cast<ReliefKind>(range.kind), range.firstVertex, range.vertexCount});
    }
    if (!validReliefRanges(tile)) throw std::runtime_error("Invalid ENC relief vertex ranges");
}

void recoverLegacyAreas(Tile& tile) {
    // Source-less legacy caches have no feature identity. Their solid map
    // triangles can still supply the background of the relief view.
    for (std::uint32_t i = 0; i < tile.vertices.size(); i += 3) {
        const auto triangle = std::span(tile.vertices).subspan(i, 3);
        if (!std::ranges::all_of(triangle, [](const Vertex& vertex) {
                return vertex.u < 0 && vertex.offsetX == 0 && vertex.offsetY == 0;
            })) continue;
        auto& ranges = tile.reliefRanges;
        if (!ranges.empty() && ranges.back().firstVertex + ranges.back().vertexCount == i) {
            ranges.back().vertexCount += 3;
        } else {
            ranges.push_back({ReliefKind::area, i, 3});
        }
    }
}

bool validView(const View& view) {
    return std::isfinite(view.metersPerPixel) && view.metersPerPixel > 0.0 && view.metersPerPixel <= worldWidth &&
           std::abs(view.center.x) <= worldWidth * 0.5 && std::abs(view.center.y) <= worldWidth * 0.5 &&
           std::abs(view.rotation) <= 180.0 && view.tilt >= 0.0 && view.tilt <= maximumViewTilt;
}

struct CompactFileHeader {
    std::uint64_t payloadBytes;
    std::uint64_t frameBytes;
};
static_assert(sizeof(CompactFileHeader) == 16);

struct CompactTileHeader {
    Point origin;
    Bounds bounds;
    std::uint32_t vertexCount; // Triangle corners, as drawn.
    std::uint32_t order;
    float maxMetersPerPixel;
    std::uint32_t plainCount; // Distinct plain solid vertices.
    std::uint32_t fullCount; // Distinct other vertices.
    std::uint32_t reliefRangeCount;
};
static_assert(sizeof(CompactTileHeader) == 72);

// Most chart vertices are untextured map geometry: no offset, no atlas
// coordinates and no scale. Only their position and colour are stored.
bool plainSolid(const Vertex& vertex) {
    return std::bit_cast<std::uint32_t>(vertex.offsetX) == 0 && std::bit_cast<std::uint32_t>(vertex.offsetY) == 0 &&
           std::bit_cast<std::uint32_t>(vertex.u) == std::bit_cast<std::uint32_t>(-1.0F) &&
           std::bit_cast<std::uint32_t>(vertex.v) == 0 && std::bit_cast<std::uint32_t>(vertex.offsetScale) == 0;
}

template<std::size_t Words>
struct BitsHash {
    std::size_t operator()(const std::array<std::uint32_t, Words>& words) const {
        std::uint64_t hash = 0x9e3779b97f4a7c15ULL;
        for (const auto word : words) {
            hash ^= word;
            hash *= 0xbf58476d1ce4e5b9ULL;
            hash ^= hash >> 31U;
        }
        return static_cast<std::size_t>(hash);
    }
};

class Payload {
public:
    void put(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        bytes_.insert(bytes_.end(), bytes, bytes + size);
        if (bytes_.size() > maxCacheBytes) throw std::runtime_error("ENC render cache exceeds 512 MiB per cell");
    }

    template<typename T>
    void put(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        put(&value, sizeof(value));
    }

    template<typename T>
    void putAll(const std::vector<T>& values) {
        static_assert(std::is_trivially_copyable_v<T>);
        if (!values.empty()) put(values.data(), values.size() * sizeof(T));
    }

    [[nodiscard]] std::span<const std::uint8_t> bytes() const { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
};

class Cursor {
public:
    explicit Cursor(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    std::span<const std::uint8_t> take(std::size_t size) {
        if (size > bytes_.size()) throw std::runtime_error("Truncated ENC render cache");
        const auto result = bytes_.first(size);
        bytes_ = bytes_.subspan(size);
        return result;
    }

    template<typename T>
    T take() {
        static_assert(std::is_trivially_copyable_v<T>);
        T value{};
        std::memcpy(&value, take(sizeof(T)).data(), sizeof(T));
        return value;
    }

    template<typename T>
    std::span<const std::uint8_t> takeArray(std::size_t count) {
        if (count > bytes_.size() / sizeof(T)) throw std::runtime_error("Truncated ENC render cache");
        return take(count * sizeof(T));
    }

    [[nodiscard]] std::size_t remaining() const { return bytes_.size(); }

private:
    std::span<const std::uint8_t> bytes_;
};

template<typename T>
T element(std::span<const std::uint8_t> values, std::size_t index) {
    T value{};
    std::memcpy(&value, values.data() + index * sizeof(T), sizeof(T));
    return value;
}

void encodeTile(Payload& payload, const Tile& geometry) {
    std::unordered_map<std::array<std::uint32_t, 3>, std::uint32_t, BitsHash<3>> plainIndex;
    std::unordered_map<std::array<std::uint32_t, 8>, std::uint32_t, BitsHash<8>> fullIndex;
    std::vector<float> xs, ys;
    std::vector<std::uint32_t> colors;
    std::vector<Vertex> full;
    // Full vertices are numbered after all plain ones; mark them until the count is known.
    constexpr std::uint32_t fullBit = 1U << 31U;
    std::vector<std::uint32_t> indices;
    indices.reserve(geometry.vertices.size());
    for (const auto& vertex : geometry.vertices) {
        if (plainSolid(vertex)) {
            const std::array key{std::bit_cast<std::uint32_t>(vertex.x), std::bit_cast<std::uint32_t>(vertex.y),
                                 vertex.rgba};
            const auto [found, inserted] = plainIndex.try_emplace(key, static_cast<std::uint32_t>(xs.size()));
            if (inserted) {
                xs.push_back(vertex.x);
                ys.push_back(vertex.y);
                colors.push_back(vertex.rgba);
            }
            indices.push_back(found->second);
        } else {
            const auto key = std::bit_cast<std::array<std::uint32_t, 8>>(vertex);
            const auto [found, inserted] = fullIndex.try_emplace(key, static_cast<std::uint32_t>(full.size()));
            if (inserted) full.push_back(vertex);
            indices.push_back(found->second | fullBit);
        }
    }
    const auto plainCount = static_cast<std::uint32_t>(xs.size());
    for (auto& index : indices) {
        if (index & fullBit) index = plainCount + (index & ~fullBit);
    }
    payload.put(CompactTileHeader{geometry.origin, geometry.bounds,
                                  static_cast<std::uint32_t>(geometry.vertices.size()), geometry.order,
                                  geometry.maxMetersPerPixel, plainCount, static_cast<std::uint32_t>(full.size()),
                                  static_cast<std::uint32_t>(geometry.reliefRanges.size())});
    // Coordinates and colours in separate runs compress better than whole vertices.
    payload.putAll(xs);
    payload.putAll(ys);
    payload.putAll(colors);
    payload.putAll(full);
    if (plainCount + full.size() <= 0x10000U) {
        std::vector<std::uint16_t> narrow(indices.begin(), indices.end());
        payload.putAll(narrow);
    } else {
        payload.putAll(indices);
    }
    for (const auto& range : geometry.reliefRanges) {
        payload.put(ReliefRangeHeader{static_cast<std::uint32_t>(range.kind), range.firstVertex, range.vertexCount});
    }
}

void decodeTile(Cursor& cursor, Tile& geometry) {
    const auto tile = cursor.take<CompactTileHeader>();
    const auto distinct = static_cast<std::uint64_t>(tile.plainCount) + tile.fullCount;
    if (!validTile(TileHeader{tile.origin, tile.bounds, tile.vertexCount, tile.order, tile.maxMetersPerPixel}) ||
        distinct == 0 || distinct > tile.vertexCount || tile.reliefRangeCount > tile.vertexCount / 3) {
        throw std::runtime_error("Invalid ENC render cache tile");
    }
    geometry.origin = tile.origin;
    geometry.bounds = tile.bounds;
    geometry.order = tile.order;
    geometry.maxMetersPerPixel = tile.maxMetersPerPixel;
    const auto xs = cursor.takeArray<float>(tile.plainCount);
    const auto ys = cursor.takeArray<float>(tile.plainCount);
    const auto colors = cursor.takeArray<std::uint32_t>(tile.plainCount);
    const auto full = cursor.takeArray<Vertex>(tile.fullCount);
    const bool narrow = distinct <= 0x10000U;
    const auto indices = narrow ? cursor.takeArray<std::uint16_t>(tile.vertexCount)
                                : cursor.takeArray<std::uint32_t>(tile.vertexCount);
    geometry.vertices.resize(tile.vertexCount);
    for (std::size_t i = 0; i < geometry.vertices.size(); ++i) {
        const std::uint32_t index = narrow ? element<std::uint16_t>(indices, i) : element<std::uint32_t>(indices, i);
        if (index < tile.plainCount) {
            geometry.vertices[i] = Vertex{element<float>(xs, index), element<float>(ys, index), 0, 0,
                                          element<std::uint32_t>(colors, index)};
        } else if (index < distinct) {
            geometry.vertices[i] = element<Vertex>(full, index - tile.plainCount);
        } else {
            throw std::runtime_error("Invalid ENC render cache vertex index");
        }
    }
    geometry.reliefRanges.reserve(tile.reliefRangeCount);
    for (std::uint32_t i = 0; i < tile.reliefRangeCount; ++i) {
        const auto range = cursor.take<ReliefRangeHeader>();
        if (!validReliefKind(range.kind)) throw std::runtime_error("Invalid ENC relief feature kind");
        geometry.reliefRanges.push_back({static_cast<ReliefKind>(range.kind), range.firstVertex, range.vertexCount});
    }
    if (!validReliefRanges(geometry)) throw std::runtime_error("Invalid ENC relief vertex ranges");
}

Chart readCompact(std::span<const std::uint8_t> bytes) {
    constexpr auto overhead = compactMagic.size() + sizeof(CompactFileHeader) + sizeof(std::uint64_t);
    if (bytes.size() < overhead) throw std::runtime_error("Truncated ENC render cache");
    const auto checked = bytes.first(bytes.size() - sizeof(std::uint64_t));
    Xxh64 checksum;
    checksum.add(checked.data(), checked.size());
    if (element<std::uint64_t>(bytes.subspan(checked.size()), 0) != checksum.value()) {
        throw std::runtime_error("ENC render cache checksum or length mismatch");
    }
    const auto file = element<CompactFileHeader>(bytes.subspan(compactMagic.size()), 0);
    if (file.frameBytes != bytes.size() - overhead || file.payloadBytes > maxCacheBytes) {
        throw std::runtime_error("ENC render cache checksum or length mismatch");
    }
    const auto payload = zstdDecompress(bytes.subspan(compactMagic.size() + sizeof(file), file.frameBytes),
                                        file.payloadBytes);
    Cursor cursor(payload);
    const auto header = cursor.take<ChartHeader>();
    if (!validHeader(header) || header.tileCount > cursor.remaining() / sizeof(CompactTileHeader)) {
        throw std::runtime_error("Invalid ENC render cache header");
    }
    Chart result;
    result.bounds = header.bounds;
    result.compilationScale = header.compilationScale;
    result.usageBand = header.usageBand;
    const auto name = cursor.take(header.nameBytes);
    result.name.assign(name.begin(), name.end());
    result.tiles.resize(header.tileCount);
    for (auto& geometry : result.tiles) decodeTile(cursor, geometry);
    if (cursor.remaining() != 0) throw std::runtime_error("ENC render cache checksum or length mismatch");
    return result;
}

Chart readLegacy(std::span<const std::uint8_t> bytes) {
    Reader reader(bytes);
    const auto format = reader.format();
    if (format != cacheMagic && format != crcCacheMagic && format != previousCacheMagic) {
        throw std::runtime_error("Unsupported ENC render cache version");
    }
    const auto header = reader.read<ChartHeader>();
    if (!validHeader(header) || header.nameBytes > reader.payloadRemaining() ||
        header.tileCount > (reader.payloadRemaining() - header.nameBytes) / (sizeof(TileHeader) + 3 * sizeof(Vertex))) {
        throw std::runtime_error("Invalid ENC render cache header");
    }
    Chart result;
    result.bounds = header.bounds;
    result.compilationScale = header.compilationScale;
    result.usageBand = header.usageBand;
    result.name.resize(header.nameBytes);
    reader.read(result.name.data(), result.name.size());
    result.tiles.reserve(header.tileCount);
    for (std::uint32_t index = 0; index < header.tileCount; ++index) {
        const auto tile = reader.read<TileHeader>();
        if (!validTile(tile) || tile.vertexCount > reader.payloadRemaining() / sizeof(Vertex)) {
            throw std::runtime_error("Invalid ENC render cache tile");
        }
        auto& geometry = result.tiles.emplace_back();
        geometry.origin = tile.origin;
        geometry.bounds = tile.bounds;
        geometry.order = tile.order;
        geometry.maxMetersPerPixel = tile.maxMetersPerPixel;
        geometry.vertices.resize(static_cast<std::size_t>(tile.vertexCount));
        reader.read(geometry.vertices.data(), geometry.vertices.size() * sizeof(Vertex));
        if (!reader.validatedOnWrite() && !validVertices(geometry.vertices)) {
            throw std::runtime_error("Invalid ENC render cache vertices");
        }
        if (format != previousCacheMagic) {
            readReliefRanges(reader, geometry);
        } else {
            recoverLegacyAreas(geometry);
        }
    }
    reader.finish();
    return result;
}

template<typename T>
std::span<const std::uint8_t> asBytes(const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    return {reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)};
}

} // namespace

Chart readCache(const fs::path& path) {
    // One read brings in the whole file; the earlier formats are parsed from memory too.
    const auto bytes = readWholeFile(path, maxCacheBytes);
    if (bytes.size() >= compactMagic.size() &&
        std::memcmp(bytes.data(), compactMagic.data(), compactMagic.size()) == 0) {
        return readCompact(bytes);
    }
    return readLegacy(bytes);
}

void writeCache(const fs::path& path, const Chart& chart) {
    if (chart.name.size() > maxNameBytes || chart.tiles.size() > maxTiles) {
        throw std::runtime_error("ENC render cache metadata exceeds size limits");
    }
    const ChartHeader header{chart.bounds, chart.compilationScale, chart.usageBand,
                             static_cast<std::uint32_t>(chart.name.size()),
                             static_cast<std::uint32_t>(chart.tiles.size())};
    if (!validHeader(header)) {
        throw std::runtime_error("Cannot cache invalid or empty ENC geometry");
    }
    Payload payload;
    payload.put(header);
    payload.put(chart.name.data(), chart.name.size());
    for (const auto& geometry : chart.tiles) {
        const TileHeader tile{geometry.origin, geometry.bounds, geometry.vertices.size(),
                              geometry.order, geometry.maxMetersPerPixel};
        if (!validTile(tile) || tile.vertexCount > maxCacheBytes / sizeof(Vertex) ||
            !validVertices(geometry.vertices) || !validReliefRanges(geometry)) {
            throw std::runtime_error("Cannot cache invalid ENC tile");
        }
        encodeTile(payload, geometry);
    }
    const auto frame = zstdCompress(payload.bytes());
    const CompactFileHeader file{payload.bytes().size(), frame.size()};
    Xxh64 checksum;
    checksum.add(compactMagic.data(), compactMagic.size());
    checksum.add(&file, sizeof(file));
    checksum.add(frame.data(), frame.size());
    const auto trailer = checksum.value();
    publishFile(path, {asBytes(compactMagic), asBytes(file), frame, asBytes(trailer)});
}

std::optional<NoaaSession> readNoaaSession(const fs::path& cacheDirectory) {
    const auto path = cacheDirectory / "last-noaa-view";
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) ||
        fs::file_size(path, error) > 1024 || error) {
        return std::nullopt;
    }
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    NoaaSession session;
    auto& view = session.view;
    std::string format;
    std::size_t count{};
    if (!(input >> format >> view.center.x >> view.center.y >> view.metersPerPixel)) {
        return std::nullopt;
    }
    if (format == sessionMagic) {
        if (!(input >> view.rotation >> view.tilt)) return std::nullopt;
    } else if (format != previousSessionMagic) {
        return std::nullopt;
    }
    if (!(input >> count) || !validView(view) || count == 0 || count > maxNoaaSessionCells) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < count; ++i) {
        std::string cell;
        if (!(input >> cell)) return std::nullopt;
        try {
            session.cells.push_back(normalizeNoaaCell(cell));
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
    }
    if (input >> format || input.bad()) return std::nullopt;
    return session;
}

void writeNoaaSession(const fs::path& cacheDirectory, const NoaaSession& session) {
    if (!validView(session.view) || session.cells.empty() || session.cells.size() > maxNoaaSessionCells) {
        throw std::runtime_error("Invalid NOAA session view or cell count");
    }
    StagedFile publication(cacheDirectory / "last-noaa-view");
    std::ofstream output(publication.path());
    output.imbue(std::locale::classic());
    output.exceptions(std::ios::badbit | std::ios::failbit);
    const auto& view = session.view;
    output << sessionMagic << '\n' << std::setprecision(std::numeric_limits<double>::max_digits10)
           << view.center.x << ' ' << view.center.y << ' ' << view.metersPerPixel << ' '
           << view.rotation << ' ' << view.tilt << ' ' << session.cells.size() << '\n';
    for (const auto& cell : session.cells) output << normalizeNoaaCell(cell) << '\n';
    output.close();
    publication.publish();
}

} // namespace chart
