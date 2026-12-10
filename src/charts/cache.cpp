/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/cache.hpp"
#include "core/navigation.hpp"
#include "noaa/noaa_cell.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/cache_file.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#include <zstd.h>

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
constexpr std::array<char, 8> cacheMagic{'E', 'N', 'C', 'M', 'E', 'S', 'H', '7'};
constexpr std::size_t maxCacheBytes = 512ULL * 1024 * 1024;
constexpr std::size_t maxNameBytes = 1024;
constexpr std::size_t maxTiles = 250'000;
constexpr auto sessionMagic = "NOAA-INTERACTIVE-VIEW-2";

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
    PortrayalRejections rejected;
};
static_assert(sizeof(ChartHeader) == 56);

struct ReliefRangeHeader {
    std::uint32_t kind;
    std::uint32_t firstVertex;
    std::uint32_t vertexCount;
};
static_assert(sizeof(ReliefRangeHeader) == 12);

struct LayoutRangeHeader {
    std::uint32_t group;
    std::uint32_t firstVertex;
    std::uint32_t vertexCount;
    float rank;
    std::uint32_t flags;
};
static_assert(sizeof(LayoutRangeHeader) == 20);
constexpr std::uint32_t movableFlag = 0x100;

bool validHeader(const ChartHeader& header) {
    return header.bounds.valid() && header.usageBand <= 6 && header.nameBytes > 0 &&
           header.nameBytes <= maxNameBytes && header.tileCount > 0 && header.tileCount <= maxTiles;
}

bool validTile(Point origin, const Bounds& bounds, std::uint64_t vertexCount, float maxMetersPerPixel) {
    return bounds.valid() && std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(maxMetersPerPixel) &&
           maxMetersPerPixel >= 0 && vertexCount > 0 && vertexCount % 3 == 0;
}

bool validLayer(ChartLayer layer, SoundingUnit unit) {
    return layer <= ChartLayer::coastline && unit <= SoundingUnit::fathoms &&
           (layer == ChartLayer::soundings || unit == SoundingUnit::metres);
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

bool validLayoutRanges(const Tile& tile) {
    std::size_t end = 0;
    for (const auto& range : tile.layoutRanges) {
        if (!range.group || range.kind == LayoutKind::none || range.kind > LayoutKind::text ||
            !std::isfinite(range.rank) || range.firstVertex < end || range.firstVertex % 3 ||
            range.firstVertex > tile.vertices.size() || !range.vertexCount || range.vertexCount % 3 ||
            range.vertexCount > tile.vertices.size() - range.firstVertex) return false;
        end = static_cast<std::size_t>(range.firstVertex) + range.vertexCount;
        const auto corners = std::span(tile.vertices).subspan(range.firstVertex, range.vertexCount);
        const auto& anchor = corners.front();
        if (!std::ranges::all_of(corners, [&](const Vertex& vertex) {
                return vertex.u >= 0 && vertex.x == anchor.x && vertex.y == anchor.y;
            })) return false;
    }
    return true;
}

bool validFeatureRanges(const Tile& tile) {
    std::size_t end = 0;
    for (const auto& range : tile.featureRanges) {
        if (!range.record || range.firstVertex < end || range.firstVertex % 3 ||
            range.firstVertex > tile.vertices.size() || !range.vertexCount || range.vertexCount % 3 ||
            range.vertexCount > tile.vertices.size() - range.firstVertex || std::isinf(range.soundingDepth)) {
            return false;
        }
        end = static_cast<std::size_t>(range.firstVertex) + range.vertexCount;
    }
    return true;
}

bool validView(const View& view) {
    return std::isfinite(view.metersPerPixel) && view.metersPerPixel > 0.0 && view.metersPerPixel <= worldWidth &&
           std::abs(view.center.x) <= worldWidth * 0.5 && std::abs(view.center.y) <= worldWidth * 0.5 &&
           std::abs(view.rotation) <= 180.0 && view.tilt >= 0.0 && view.tilt <= maximumViewTilt;
}

struct FileHeader {
    std::uint64_t payloadBytes;
    std::uint64_t frameBytes;
};
static_assert(sizeof(FileHeader) == 16);

struct TileHeader {
    Point origin;
    Bounds bounds;
    std::uint32_t vertexCount; // Triangle corners, as drawn.
    std::uint32_t order;
    float maxMetersPerPixel;
    std::uint32_t plainCount; // Distinct plain solid vertices.
    std::uint32_t fullCount; // Distinct other vertices.
    std::uint32_t reliefRangeCount;
    std::uint32_t layoutRangeCount;
    std::uint32_t featureRangeCount;
    ChartLayer layer;
    SoundingUnit soundingUnit;
    std::array<std::uint8_t, 6> reserved{};
};
static_assert(sizeof(TileHeader) == 88);
static_assert(sizeof(FeatureRange) == 16);

// Untextured vertices: only position and colour are stored.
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

// The file format keeps one frame and a checksum of its compressed bytes.
class Cursor {
public:
    Cursor(std::istream& file, FileHeader header, Xxh64 checksum, std::stop_token stop)
        : file_(file), checksum_(checksum), stop_(stop), frameLeft_(header.frameBytes),
          remaining_(header.payloadBytes), decoder_(ZSTD_createDStream(), ZSTD_freeDStream) {
        if (!decoder_ || ZSTD_isError(ZSTD_initDStream(decoder_.get())) ||
            ZSTD_isError(ZSTD_DCtx_setParameter(decoder_.get(), ZSTD_d_windowLogMax, 23))) fail();
        fill();
        if (ZSTD_getFrameContentSize(buffer_.data(), incoming_.size) != header.payloadBytes) fail();
    }

    void take(void* output, std::size_t size) {
        if (size > remaining_) fail();
        ZSTD_outBuffer outgoing{output, size, 0};
        while (outgoing.pos != size) {
            if (ended_) fail();
            decode(outgoing);
        }
        remaining_ -= size;
    }

    template<typename T>
    T take() {
        static_assert(std::is_trivially_copyable_v<T>);
        T value{};
        take(&value, sizeof(value));
        return value;
    }

    template<typename T>
    std::vector<T> takeArray(std::size_t count) {
        if (count > remaining_ / sizeof(T)) fail();
        std::vector<T> values(count);
        take(values.data(), count * sizeof(T));
        return values;
    }

    void skip(std::size_t bytes) {
        std::array<std::uint8_t, 16 * 1024> scratch;
        while (bytes != 0) {
            const auto count = std::min(bytes, scratch.size());
            take(scratch.data(), count);
            bytes -= count;
        }
    }

    [[nodiscard]] std::size_t remaining() const { return remaining_; }

    void finish() {
        if (remaining_ != 0) fail();
        std::uint8_t extra{};
        ZSTD_outBuffer outgoing{&extra, sizeof(extra), 0};
        while (!ended_) {
            decode(outgoing);
            if (outgoing.pos != 0) fail();
        }
        std::uint64_t trailer{};
        if (frameLeft_ != 0 || incoming_.pos != incoming_.size ||
            !file_.read(reinterpret_cast<char*>(&trailer), sizeof(trailer)) ||
            trailer != checksum_.value() || file_.peek() != std::char_traits<char>::eof()) fail();
    }

private:
    [[noreturn]] static void fail() {
        throw std::runtime_error("ENC render cache checksum or length mismatch");
    }

    void fill() {
        if (stop_.stop_requested()) throw std::runtime_error("Chart preparation cancelled");
        const auto count = std::min<std::size_t>(frameLeft_, buffer_.size());
        if (count != 0 && !file_.read(reinterpret_cast<char*>(buffer_.data()), count)) fail();
        checksum_.add(buffer_.data(), count);
        incoming_ = {buffer_.data(), count, 0};
        frameLeft_ -= count;
    }

    void decode(ZSTD_outBuffer& outgoing) {
        if (stop_.stop_requested()) throw std::runtime_error("Chart preparation cancelled");
        if (incoming_.pos == incoming_.size && frameLeft_ != 0) fill();
        const auto before = outgoing.pos;
        const auto consumed = incoming_.pos;
        const auto result = ZSTD_decompressStream(decoder_.get(), &outgoing, &incoming_);
        if (ZSTD_isError(result) || (result != 0 && consumed == incoming_.pos && before == outgoing.pos)) fail();
        ended_ = result == 0;
    }

    std::istream& file_;
    Xxh64 checksum_;
    std::stop_token stop_;
    std::size_t frameLeft_;
    std::size_t remaining_;
    std::unique_ptr<ZSTD_DStream, decltype(&ZSTD_freeDStream)> decoder_;
    std::array<std::uint8_t, 64 * 1024> buffer_{};
    ZSTD_inBuffer incoming_{};
    bool ended_{};
};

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
    payload.put(TileHeader{geometry.origin, geometry.bounds,
                                  static_cast<std::uint32_t>(geometry.vertices.size()), geometry.order,
                                  geometry.maxMetersPerPixel, plainCount, static_cast<std::uint32_t>(full.size()),
                                  static_cast<std::uint32_t>(geometry.reliefRanges.size()),
                                  static_cast<std::uint32_t>(geometry.layoutRanges.size()),
                                  static_cast<std::uint32_t>(geometry.featureRanges.size()),
                                  geometry.layer, geometry.soundingUnit});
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
    for (const auto& range : geometry.layoutRanges) {
        payload.put(LayoutRangeHeader{range.group, range.firstVertex, range.vertexCount, range.rank,
            static_cast<std::uint32_t>(range.kind) | (range.movable ? movableFlag : 0U)});
    }
    payload.putAll(geometry.featureRanges);
}

std::size_t tilePayloadBytes(const TileHeader& tile) {
    const auto distinct = static_cast<std::uint64_t>(tile.plainCount) + tile.fullCount;
    if (!validTile(tile.origin, tile.bounds, tile.vertexCount, tile.maxMetersPerPixel) ||
        tile.vertexCount > maxCacheBytes / sizeof(Vertex) || distinct == 0 || distinct > tile.vertexCount ||
        tile.reliefRangeCount > tile.vertexCount / 3 ||
        tile.layoutRangeCount > tile.vertexCount / 3 || tile.featureRangeCount > tile.vertexCount / 3 ||
        !validLayer(tile.layer, tile.soundingUnit) || tile.reserved != decltype(tile.reserved){}) {
        throw std::runtime_error("Invalid ENC render cache tile");
    }
    const bool narrow = distinct <= 0x10000U;
    return static_cast<std::size_t>(tile.plainCount) * 12 +
        static_cast<std::size_t>(tile.fullCount) * sizeof(Vertex) +
        static_cast<std::size_t>(tile.vertexCount) * (narrow ? sizeof(std::uint16_t) : sizeof(std::uint32_t)) +
        static_cast<std::size_t>(tile.reliefRangeCount) * sizeof(ReliefRangeHeader) +
        static_cast<std::size_t>(tile.layoutRangeCount) * sizeof(LayoutRangeHeader) +
        static_cast<std::size_t>(tile.featureRangeCount) * sizeof(FeatureRange);
}

std::size_t tileResidentBytes(const TileHeader& tile) {
    return static_cast<std::size_t>(tile.vertexCount) * sizeof(Vertex) +
        static_cast<std::size_t>(tile.reliefRangeCount) * sizeof(ReliefRange) +
        static_cast<std::size_t>(tile.layoutRangeCount) * sizeof(LayoutRange) +
        static_cast<std::size_t>(tile.featureRangeCount) * sizeof(FeatureRange);
}

bool intersectsPage(Bounds region, Bounds tile) {
    const auto shift = std::round((region.center().x - tile.center().x) / worldWidth) * worldWidth;
    tile.west += shift;
    tile.east += shift;
    return region.intersects(tile);
}

void decodeTile(Cursor& cursor, const TileHeader& tile, std::size_t payload, Tile& geometry,
                const ResourceManager* resources) {
    geometry.origin = tile.origin;
    geometry.bounds = tile.bounds;
    geometry.order = tile.order;
    geometry.maxMetersPerPixel = tile.maxMetersPerPixel;
    geometry.layer = tile.layer;
    geometry.soundingUnit = tile.soundingUnit;
    const auto distinct = static_cast<std::uint64_t>(tile.plainCount) + tile.fullCount;
    const bool narrow = distinct <= 0x10000U;
    ResourceReservation work;
    if (resources) {
        // Relief and feature ranges are decoded directly into resident storage.
        const auto residentPayload = static_cast<std::size_t>(tile.reliefRangeCount) * sizeof(ReliefRangeHeader) +
            static_cast<std::size_t>(tile.featureRangeCount) * sizeof(FeatureRange);
        auto charge = resources->tryReserve(ResourceKind::decompression, payload - residentPayload);
        if (!charge) throw ResourcePressure("Chart tile decoding workspace");
        work = std::move(*charge);
    }
    const auto xs = cursor.takeArray<float>(tile.plainCount);
    const auto ys = cursor.takeArray<float>(tile.plainCount);
    const auto colors = cursor.takeArray<std::uint32_t>(tile.plainCount);
    const auto full = cursor.takeArray<Vertex>(tile.fullCount);
    const auto narrowIndices = cursor.takeArray<std::uint16_t>(narrow ? tile.vertexCount : 0);
    const auto wideIndices = cursor.takeArray<std::uint32_t>(narrow ? 0 : tile.vertexCount);
    geometry.vertices.resize(tile.vertexCount);
    for (std::size_t i = 0; i < geometry.vertices.size(); ++i) {
        const std::uint32_t index = narrow ? narrowIndices[i] : wideIndices[i];
        if (index < tile.plainCount) {
            geometry.vertices[i] = Vertex{xs[index], ys[index], 0, 0, colors[index]};
        } else if (index < distinct) {
            geometry.vertices[i] = full[index - tile.plainCount];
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
    const auto layout = cursor.takeArray<LayoutRangeHeader>(tile.layoutRangeCount);
    geometry.layoutRanges.reserve(tile.layoutRangeCount);
    for (std::uint32_t i = 0; i < tile.layoutRangeCount; ++i) {
        const auto& range = layout[i];
        if ((range.flags & ~movableFlag) > static_cast<std::uint32_t>(LayoutKind::text)) {
            throw std::runtime_error("Invalid ENC annotation kind");
        }
        geometry.layoutRanges.push_back({range.group, range.firstVertex, range.vertexCount, range.rank,
            static_cast<LayoutKind>(range.flags & ~movableFlag), (range.flags & movableFlag) != 0});
    }
    if (!validLayoutRanges(geometry)) throw std::runtime_error("Invalid ENC annotation vertex ranges");
    geometry.featureRanges = cursor.takeArray<FeatureRange>(tile.featureRangeCount);
    if (!validFeatureRanges(geometry)) throw std::runtime_error("Invalid ENC pick vertex ranges");
}


template<typename T>
std::span<const std::uint8_t> asBytes(const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    return {reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)};
}

} // namespace

Chart readCache(const fs::path& path, const ResourceManager* resources, std::stop_token stop, ChartCacheRead options) {
    if (options.region && !options.region->valid()) throw std::invalid_argument("Invalid ENC mesh page region");
    std::ifstream input(path, std::ios::binary);
    std::array<char, cacheMagic.size()> magic{};
    FileHeader file{};
    if (!input.read(magic.data(), magic.size()) || magic != cacheMagic ||
        !input.read(reinterpret_cast<char*>(&file), sizeof(file)) ||
        file.frameBytes > maxCacheBytes || file.payloadBytes > maxCacheBytes) {
        throw std::runtime_error("Unsupported or truncated ENC render cache");
    }
    ResourceReservation working, resident;
    if (resources) {
        // The accepted Zstd window is capped at 8 MiB, plus small codec and I/O buffers.
        const auto estimate = std::min<std::size_t>(file.payloadBytes, 8 * 1024 * 1024) + 512 * 1024;
        auto scratch = resources->reserve(ResourceKind::decompression, estimate, stop, currentJobPriority(),
                                          std::chrono::milliseconds(350));
        if (!scratch) throw ResourcePressure("Chart cache decoder");
        working = std::move(*scratch);
        auto charge = resources->tryReserve(ResourceKind::completedResult, sizeof(Chart));
        if (!charge) throw ResourcePressure("Decoded chart residency");
        resident = std::move(*charge);
    }
    Xxh64 checksum;
    checksum.add(magic.data(), magic.size());
    checksum.add(&file, sizeof(file));
    Cursor cursor(input, file, checksum, stop);
    const auto header = cursor.take<ChartHeader>();
    if (!validHeader(header) || header.tileCount > cursor.remaining() / sizeof(TileHeader)) {
        throw std::runtime_error("Invalid ENC render cache header");
    }
    std::size_t used = sizeof(Chart);
    const auto claim = [&](std::size_t bytes) {
        if (used > options.residentLimit || bytes > options.residentLimit - used || !resident.tryGrow(bytes)) {
            throw ResourcePressure(options.region ? "Visible ENC mesh page exceeds the residency budget" :
                                                    "Decoded ENC mesh exceeds the residency budget");
        }
        used += bytes;
    };
    Chart result;
    result.bounds = header.bounds;
    result.compilationScale = header.compilationScale;
    result.usageBand = header.usageBand;
    result.rejected = header.rejected;
    claim(header.nameBytes);
    result.name.resize(header.nameBytes);
    cursor.take(result.name.data(), result.name.size());
    if (!options.region) {
        claim(static_cast<std::size_t>(header.tileCount) * sizeof(Tile));
        result.tiles.reserve(header.tileCount);
    }
    bool hasCoverageTiles = false;
    for (std::uint32_t index = 0; index < header.tileCount; ++index) {
        if (stop.stop_requested()) throw std::runtime_error("Chart preparation cancelled");
        const auto tile = cursor.take<TileHeader>();
        const auto payload = tilePayloadBytes(tile);
        if (payload > cursor.remaining()) throw std::runtime_error("Truncated ENC render cache tile");
        hasCoverageTiles |= tile.order == coverageTileOrder;
        if (options.region && !intersectsPage(*options.region, tile.bounds)) {
            cursor.skip(payload);
            continue;
        }
        if (result.tiles.size() == result.tiles.capacity()) {
            const auto capacity = result.tiles.capacity();
            const auto remaining = (options.residentLimit - used) / sizeof(Tile);
            const auto growth = std::min({std::max<std::size_t>(1, capacity),
                static_cast<std::size_t>(header.tileCount) - capacity, remaining});
            if (growth == 0) throw ResourcePressure("Visible ENC mesh page exceeds the residency budget");
            claim(growth * sizeof(Tile));
            result.tiles.reserve(capacity + growth);
        }
        claim(tileResidentBytes(tile));
        decodeTile(cursor, tile, payload, result.tiles.emplace_back(), resources);
    }
    cursor.finish();
    if (options.region && result.tiles.size() != header.tileCount) {
        result.meshPage = ChartMeshPage{*options.region, hasCoverageTiles};
    }
    if (resources) result.managedMemory = std::make_shared<ResourceReservation>(std::move(resident));
    return result;
}

void writeCache(const fs::path& path, const Chart& chart) {
    if (chart.meshPage) throw std::invalid_argument("Cannot persist an incomplete ENC mesh page as a chart");
    if (chart.name.size() > maxNameBytes || chart.tiles.size() > maxTiles) {
        throw std::runtime_error("ENC render cache metadata exceeds size limits");
    }
    const ChartHeader header{chart.bounds, chart.compilationScale, chart.usageBand,
                             static_cast<std::uint32_t>(chart.name.size()),
                             static_cast<std::uint32_t>(chart.tiles.size()), chart.rejected};
    if (!validHeader(header)) {
        throw std::runtime_error("Cannot cache invalid or empty ENC geometry");
    }
    Payload payload;
    payload.put(header);
    payload.put(chart.name.data(), chart.name.size());
    for (const auto& geometry : chart.tiles) {
        if (!validTile(geometry.origin, geometry.bounds, geometry.vertices.size(), geometry.maxMetersPerPixel) ||
            geometry.vertices.size() > maxCacheBytes / sizeof(Vertex) ||
            !validVertices(geometry.vertices) || !validReliefRanges(geometry) || !validLayoutRanges(geometry) ||
            !validFeatureRanges(geometry) ||
            !validLayer(geometry.layer, geometry.soundingUnit)) {
            throw std::runtime_error("Cannot cache invalid ENC tile");
        }
        encodeTile(payload, geometry);
    }
    const auto frame = zstdCompress(payload.bytes());
    const FileHeader file{payload.bytes().size(), frame.size()};
    Xxh64 checksum;
    checksum.add(cacheMagic.data(), cacheMagic.size());
    checksum.add(&file, sizeof(file));
    checksum.add(frame.data(), frame.size());
    const auto trailer = checksum.value();
    publishFile(path, {asBytes(cacheMagic), asBytes(file), frame, asBytes(trailer)});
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
    if (format != sessionMagic || !(input >> view.rotation >> view.tilt)) return std::nullopt;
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
