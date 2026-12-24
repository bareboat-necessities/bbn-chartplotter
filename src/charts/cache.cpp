/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "serde/binary.hpp"
#include "charts/cache.hpp"
#include "core/navigation.hpp"
#include "noaa/noaa_cell.hpp"
#include "scheduler/resource_manager.hpp"
#include "cache/cache_file.hpp"
#include "util/xxhash64.hpp"

#include <zstd.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <array>
#include <bit>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstddef>
#include <fstream>
#include <iomanip>
#include <locale>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>

namespace chart {
namespace {

namespace fs = std::filesystem;

// Advance the little-endian format signature whenever this layout changes.
constexpr std::array<char, 8> pageMagic{'E', 'N', 'C', 'P', 'A', 'G', '1', '5'};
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
    double safetyDepth;
    double requestedContour;
    double effectiveContour;
    std::uint64_t safetyFlags;
};
static_assert(sizeof(ChartHeader) == 88);
constexpr std::size_t meshFramesOffset = pageMagic.size() + sizeof(ChartHeader);
constexpr std::uint64_t safetySettingsStored = 1;
constexpr std::uint64_t safetyContourFound = 2;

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
    std::uint32_t reserved{};
};
static_assert(sizeof(LayoutRangeHeader) == 24);

struct VisibilityHeader {
    std::uint64_t feature;
    std::uint64_t parent;
    std::uint32_t sourceScale;
    std::uint32_t ruleScale;
    float fallbackMpp;
    float compilationMpp;
};
static_assert(sizeof(VisibilityHeader) == 32);

struct ControllerHeader {
    Point anchor;
    std::uint32_t flags;
    std::uint32_t supportFlags;
};
static_assert(sizeof(ControllerHeader) == 24);
constexpr std::uint32_t movableFlag = 1U << 8;
constexpr std::uint32_t mandatoryFlag = 1U << 9;
constexpr std::uint32_t dependentGeometryFlag = 1U << 10;
constexpr std::uint32_t ruleOverridesSourceFlag = 1U << 11;
constexpr std::uint32_t isolatedSoundingFlag = 1U << 12;
constexpr std::uint32_t reservedLayoutFlags = 0xe000;
constexpr unsigned visibilityClassShift = 16;
constexpr unsigned scaleSourceShift = 24;
constexpr std::uint32_t byteMask = 0xff;

bool validVisibilityMetadata(const VisibilityMetadata& visibility) {
    return visibility.category <= VisibilityClass::annotation && visibility.source <= ScaleSource::s101 &&
        std::isfinite(visibility.fallbackMpp) && visibility.fallbackMpp >= 0 &&
        std::isfinite(visibility.compilationMpp) && visibility.compilationMpp >= 0;
}

std::uint32_t visibilityFlags(const VisibilityMetadata& visibility) {
    return (visibility.mandatory ? mandatoryFlag : 0U) |
        (visibility.dependentGeometry ? dependentGeometryFlag : 0U) |
        (visibility.ruleOverridesSource ? ruleOverridesSourceFlag : 0U) |
        (visibility.isolatedSounding ? isolatedSoundingFlag : 0U) |
        (static_cast<std::uint32_t>(visibility.category) << visibilityClassShift) |
        (static_cast<std::uint32_t>(visibility.source) << scaleSourceShift);
}

VisibilityHeader encodeVisibility(const VisibilityMetadata& visibility) {
    return {visibility.feature, visibility.parent, visibility.sourceScale, visibility.ruleScale,
            visibility.fallbackMpp, visibility.compilationMpp};
}

VisibilityMetadata decodeVisibility(const VisibilityHeader& header, std::uint32_t flags) {
    return {.feature = header.feature, .parent = header.parent, .sourceScale = header.sourceScale,
            .ruleScale = header.ruleScale, .fallbackMpp = header.fallbackMpp, .compilationMpp = header.compilationMpp,
            .category = static_cast<VisibilityClass>((flags >> visibilityClassShift) & byteMask),
            .source = static_cast<ScaleSource>(flags >> scaleSourceShift),
            .mandatory = (flags & mandatoryFlag) != 0, .dependentGeometry = (flags & dependentGeometryFlag) != 0,
            .ruleOverridesSource = (flags & ruleOverridesSourceFlag) != 0,
            .isolatedSounding = (flags & isolatedSoundingFlag) != 0};
}

bool validHeader(const ChartHeader& header) {
    return header.bounds.valid() && header.usageBand <= 6 && header.nameBytes > 0 &&
           header.nameBytes <= maxNameBytes && header.tileCount > 0 && header.tileCount <= maxTiles &&
           (header.safetyFlags == 0 || (header.safetyFlags <= (safetySettingsStored | safetyContourFound) &&
            (header.safetyFlags & safetySettingsStored) && std::isfinite(header.safetyDepth) &&
            std::isfinite(header.requestedContour) && header.safetyDepth >= 0 && header.requestedContour >= 0 &&
            (!(header.safetyFlags & safetyContourFound) || (std::isfinite(header.effectiveContour) &&
             header.effectiveContour >= header.requestedContour))));
}

bool validTile(Point origin, const Bounds& bounds, std::uint64_t vertexCount, float maxMetersPerPixel) {
    return bounds.valid() && std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(maxMetersPerPixel) &&
           maxMetersPerPixel >= 0 && vertexCount > 0 && vertexCount % 3 == 0;
}

bool validLayer(ChartLayer layer, SoundingUnit unit) {
    return layer <= ChartLayer::coastline && (unit == SoundingUnit::any ||
        (unit <= SoundingUnit::fathoms && (layer == ChartLayer::symbols || layer == ChartLayer::soundings)));
}

bool validVertices(const TileVertices& vertices) {
    const auto validVertex = [](const Vertex& vertex) {
        if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.offsetX) ||
            !std::isfinite(vertex.offsetY) || !std::isfinite(vertex.offsetScale)) {
            return false;
        }
        return (vertex.u == -1 && (vertex.v == 0 || (isDisplayFigure(vertex) && vertex.v <= 1))) ||
               (vertex.u >= 0 && vertex.u <= 1 && vertex.v >= 0 && vertex.v <= 1);
    };
    for (std::size_t index = 0; index < vertices.size(); index += 3) {
        const auto triangle = vertices.triangle(index);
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
           kind == static_cast<std::uint32_t>(ReliefKind::buoy) ||
           kind == static_cast<std::uint32_t>(ReliefKind::lighthouse);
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
            const auto vertices = tile.vertices.range(range.firstVertex, range.vertexCount);
            const auto& anchor = vertices.front();
            if (!std::ranges::all_of(vertices, [&](const Vertex& vertex) {
                    return vertex.x == anchor.x && vertex.y == anchor.y;
                })) return false;
        }
    }
    return true;
}

bool validLayoutRanges(const Tile& tile) {
    if (tile.visibilityControllers.size() > tile.layoutRanges.size()) return false;
    for (const auto& controller : tile.visibilityControllers) {
        const auto& visibility = controller.visibility;
        const auto& support = controller.support;
        if (!std::isfinite(controller.anchor.x) || !std::isfinite(controller.anchor.y) ||
            !visibility.feature || !validVisibilityMetadata(visibility) || visibility.dependentGeometry) return false;
        if (support.feature) {
            if (support.feature != visibility.parent || support.feature == visibility.feature ||
                (support.parent && support.parent != support.feature) || !validVisibilityMetadata(support) ||
                support.dependentGeometry) return false;
        } else if (support != VisibilityMetadata{}) {
            return false;
        }
    }
    std::size_t end = 0;
    for (const auto& range : tile.layoutRanges) {
        const bool geometry = range.kind == LayoutKind::geometry;
        if ((!geometry && !range.group) || range.kind == LayoutKind::none || range.kind > LayoutKind::geometry ||
            !validVisibilityMetadata(range.visibility) ||
            (geometry && (!range.visibility.feature || !range.visibility.dependentGeometry || range.movable)) ||
            !std::isfinite(range.rank) || range.firstVertex < end || range.firstVertex % 3 ||
            range.firstVertex > tile.vertices.size() || !range.vertexCount || range.vertexCount % 3 ||
            range.vertexCount > tile.vertices.size() - range.firstVertex) return false;
        end = static_cast<std::size_t>(range.firstVertex) + range.vertexCount;
        if (geometry) {
            if (range.group && !tile.geometryController(range)) return false;
            if (const auto* controller = tile.geometryController(range);
                controller && controller->visibility.feature != range.visibility.parent) return false;
            continue;
        }
        const auto corners = tile.vertices.range(range.firstVertex, range.vertexCount);
        const auto& anchor = corners.front();
        if (!std::ranges::all_of(corners, [&](const Vertex& vertex) {
                return (vertex.u >= 0 || range.visibility.feature) && vertex.x == anchor.x && vertex.y == anchor.y;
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
    std::array<std::uint8_t, 2> reserved{};
    float maxStandardMpp;
    std::uint32_t controllerCount;
    std::uint32_t quadCount; // Six-corner line quads stored as segments.
};
static_assert(sizeof(TileHeader) == 96);
static_assert(sizeof(FeatureRange) == 16);

struct PageEntry {
    TileHeader tile;
    FileHeader frame;
};
static_assert(sizeof(PageEntry) == 112);
// ENCPAG15 uses these types as little-endian disk records. Assert field
// boundaries as well as sizes so padding changes cannot silently shift data.
static_assert(sizeof(float) == 4 && sizeof(double) == 8);
static_assert(alignof(ChartHeader) == 8 && offsetof(ChartHeader, rejected) == 48 &&
              offsetof(ChartHeader, safetyDepth) == 56 && offsetof(ChartHeader, safetyFlags) == 80);
static_assert(alignof(TileHeader) == 8 && offsetof(TileHeader, bounds) == 16 &&
              offsetof(TileHeader, vertexCount) == 48 && offsetof(TileHeader, layer) == 80 &&
              offsetof(TileHeader, soundingUnit) == 81 && offsetof(TileHeader, maxStandardMpp) == 84 &&
              offsetof(TileHeader, quadCount) == 92 && offsetof(PageEntry, frame) == 96);
static_assert(alignof(Vertex) == 4 && offsetof(Vertex, rgba) == 16 && offsetof(Vertex, offsetScale) == 28);
static_assert(offsetof(FeatureRange, soundingDepth) == 12 && offsetof(VisibilityHeader, sourceScale) == 16 &&
              offsetof(ControllerHeader, flags) == 16 && offsetof(LayoutRangeHeader, reserved) == 20);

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

// Group bytes of equal significance before Zstd. Adjacent triangle indices
// and nearby coordinates have small differences. Arithmetic on unsigned bit
// patterns preserves all float bits (including signed zero and NaN payloads).
// Each block restarts independently and needs at most 8 KiB of scratch.
constexpr std::size_t meshBlock = 256;

template<typename T>
using MeshWord = std::conditional_t<sizeof(T) == 2, std::uint16_t, std::uint32_t>;

template<typename T>
using MeshWords = std::array<MeshWord<T>, sizeof(T) / sizeof(MeshWord<T>)>;

class Payload {
public:
    void clear() { bytes_.clear(); }
    void put(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        bytes_.raw({bytes, size});
    }

    template<typename T>
    void put(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        put(&value, sizeof(value));
    }

    template<typename T>
    void putAll(const std::vector<T>& values) {
        static_assert(std::is_trivially_copyable_v<T>);
        using Word = MeshWord<T>;
        std::array<std::uint8_t, meshBlock * sizeof(T)> block;
        for (std::size_t base = 0; base < values.size(); base += meshBlock) {
            const auto count = std::min(meshBlock, values.size() - base);
            MeshWords<T> previous{};
            for (std::size_t i = 0; i < count; ++i) {
                const auto words = std::bit_cast<MeshWords<T>>(values[base + i]);
                for (std::size_t w = 0; w < words.size(); ++w) {
                    const auto delta = static_cast<Word>(words[w] - previous[w]);
                    for (std::size_t b = 0; b < sizeof(Word); ++b) {
                        block[(w * sizeof(Word) + b) * count + i] = static_cast<std::uint8_t>(delta >> (8 * b));
                    }
                }
                previous = words;
            }
            put(block.data(), count * sizeof(T));
        }
    }

    // Byte planes of words that are already residuals, without the delta
    // step of putAll.
    template<std::size_t Words>
    void putPlanes(const std::vector<std::array<std::uint32_t, Words>>& values) {
        std::array<std::uint8_t, meshBlock * Words * 4> block;
        for (std::size_t base = 0; base < values.size(); base += meshBlock) {
            const auto count = std::min(meshBlock, values.size() - base);
            for (std::size_t i = 0; i < count; ++i) {
                for (std::size_t w = 0; w < Words; ++w) {
                    for (std::size_t b = 0; b < 4; ++b) {
                        block[(w * 4 + b) * count + i] = static_cast<std::uint8_t>(values[base + i][w] >> (8 * b));
                    }
                }
            }
            put(block.data(), count * Words * 4);
        }
    }

    [[nodiscard]] std::span<const std::uint8_t> bytes() const { return bytes_.data(); }

private:
    serde::Writer bytes_{maxCacheBytes};
};

using Decoder = std::unique_ptr<ZSTD_DStream, decltype(&ZSTD_freeDStream)>;

bool readBytes(std::FILE& input, void* output, std::size_t bytes) {
    return std::fread(output, 1, bytes, &input) == bytes;
}

// Consume one length-bounded frame and its checksum, reusing the decoder
// across independently readable frames.
class Cursor {
public:
    Cursor(std::FILE& file, FileHeader header, Xxh64 checksum, ZSTD_DStream* decoder, std::stop_token stop)
        : file_(file), checksum_(checksum), stop_(stop), frameLeft_(header.frameBytes),
          remaining_(header.payloadBytes), decoder_(decoder) {
        if (!decoder_ || ZSTD_isError(ZSTD_initDStream(decoder_)) ||
            ZSTD_isError(ZSTD_DCtx_setParameter(decoder_, ZSTD_d_windowLogMax, 23))) fail();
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
    void takeBlocks(T* values, std::size_t size) {
        using Word = MeshWord<T>;
        std::array<std::uint8_t, meshBlock * sizeof(T)> block;
        for (std::size_t base = 0; base < size; base += meshBlock) {
            const auto count = std::min(meshBlock, size - base);
            take(block.data(), count * sizeof(T));
            MeshWords<T> words{};
            for (std::size_t i = 0; i < count; ++i) {
                for (std::size_t w = 0; w < words.size(); ++w) {
                    Word delta{};
                    for (std::size_t b = 0; b < sizeof(Word); ++b) {
                        delta |= static_cast<Word>(block[(w * sizeof(Word) + b) * count + i]) << (8 * b);
                    }
                    words[w] += delta;
                }
                values[base + i] = std::bit_cast<T>(words);
            }
        }
    }

    // Decode up to one block of words written by Payload::putPlanes.
    template<std::size_t Words>
    std::size_t takePlanes(std::array<std::array<std::uint32_t, Words>, meshBlock>& values, std::size_t left) {
        const auto count = std::min(meshBlock, left);
        std::array<std::uint8_t, meshBlock * Words * 4> block;
        take(block.data(), count * Words * 4);
        for (std::size_t i = 0; i < count; ++i) {
            for (std::size_t w = 0; w < Words; ++w) {
                std::uint32_t word = 0;
                for (std::size_t b = 0; b < 4; ++b) {
                    word |= static_cast<std::uint32_t>(block[(w * 4 + b) * count + i]) << (8 * b);
                }
                values[i][w] = word;
            }
        }
        return count;
    }

    template<typename T>
    std::vector<T> takeArray(std::size_t count) {
        if (count > remaining_ / sizeof(T)) fail();
        std::vector<T> values(count);
        takeBlocks(values.data(), count);
        return values;
    }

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
            !readBytes(file_, &trailer, sizeof(trailer)) ||
            trailer != checksum_.value()) fail();
    }

private:
    [[noreturn]] static void fail() {
        throw std::runtime_error("ENC render cache checksum or length mismatch");
    }

    void fill() {
        if (stop_.stop_requested()) throw std::runtime_error("Chart preparation cancelled");
        const auto count = std::min<std::size_t>(frameLeft_, buffer_.size());
        if (count != 0 && !readBytes(file_, buffer_.data(), count)) fail();
        checksum_.add(buffer_.data(), count);
        incoming_ = {buffer_.data(), count, 0};
        frameLeft_ -= count;
    }

    void decode(ZSTD_outBuffer& outgoing) {
        if (stop_.stop_requested()) throw std::runtime_error("Chart preparation cancelled");
        if (incoming_.pos == incoming_.size && frameLeft_ != 0) fill();
        const auto before = outgoing.pos;
        const auto consumed = incoming_.pos;
        const auto result = ZSTD_decompressStream(decoder_, &outgoing, &incoming_);
        if (ZSTD_isError(result) || (result != 0 && consumed == incoming_.pos && before == outgoing.pos)) fail();
        ended_ = result == 0;
    }

    std::FILE& file_;
    Xxh64 checksum_;
    std::stop_token stop_;
    std::size_t frameLeft_;
    std::size_t remaining_;
    ZSTD_DStream* decoder_;
    std::array<std::uint8_t, 64 * 1024> buffer_;
    ZSTD_inBuffer incoming_{};
    bool ended_{};
};

// A line or pen stroke is drawn as one quad of six corners. All four
// distinct vertices share a colour, scale and solid texture coordinates,
// and their offsets are one vector and its negation:
//   line   A+ A- B+ B+ A- B-
//   stroke A+ A- B+ A- B+ B-
// A quad stores its two positions, the offset of A+ as a residual from a
// direction predicted from those positions, its colour and its scale. The
// decoder restores the same bits for every corner. Other triangles keep the
// indexed vertex dictionary.
using QuadWords = std::array<std::uint32_t, 8>;
constexpr std::uint8_t triangleItem = 0;
constexpr std::uint8_t quadItems = 8;
constexpr std::uint32_t signBit = 0x8000'0000U;
constexpr std::array<double, 4> quadPredictors{0.5, -0.5, 0.75, -0.75};

struct QuadState {
    std::uint32_t x{}, y{}, rgba{}, scale{};
};

constexpr std::uint32_t zigzag(std::uint32_t delta) { return (delta << 1U) ^ (0U - (delta >> 31U)); }
constexpr std::uint32_t unzigzag(std::uint32_t value) { return (value >> 1U) ^ (0U - (value & 1U)); }

// Only IEEE operations with one rounding each, so every platform predicts
// the same bits. Float differences have exact double products, so a fused
// multiply-add cannot change the sum.
std::array<std::uint32_t, 2> predictOffset(float ax, float ay, float bx, float by, unsigned predictor) {
    const double dx = bx - ax;
    const double dy = by - ay;
    const double squared = dx * dx + dy * dy;
    if (!(squared > 0) || !std::isfinite(squared)) return {};
    const auto length = std::sqrt(squared);
    const auto scale = quadPredictors[predictor];
    return {std::bit_cast<std::uint32_t>(static_cast<float>(-dy * scale / length)),
            std::bit_cast<std::uint32_t>(static_cast<float>(dx * scale / length))};
}

// Returns the item code of the quad starting at corner `first`, or zero.
std::uint8_t encodeQuad(const TileVertices& vertices, std::size_t first, QuadState& state,
                        std::vector<QuadWords>& quads) {
    using Bits = std::array<std::uint32_t, 8>;
    constexpr auto solidU = std::bit_cast<std::uint32_t>(-1.0F);
    // Fills and symbols fail here without reading the other five corners.
    const auto lead = vertices[first];
    if (std::bit_cast<std::uint32_t>(lead.u) != solidU || plainSolid(lead)) return 0;
    std::array<Bits, 6> c;
    c[0] = std::bit_cast<Bits>(lead);
    for (std::size_t i = 1; i < c.size(); ++i) c[i] = std::bit_cast<Bits>(vertices[first + i]);
    for (const auto& corner : c) {
        if (corner[4] != c[0][4] || corner[5] != solidU || corner[6] != 0 || corner[7] != c[0][7]) return 0;
    }
    const bool line = c[3] == c[2] && c[4] == c[1];
    if (!line && !(c[3] == c[1] && c[4] == c[2])) return 0;
    const auto& a = c[0];
    const auto& b = c[2];
    if (c[1][0] != a[0] || c[1][1] != a[1] || c[1][2] != (a[2] ^ signBit) || c[1][3] != (a[3] ^ signBit) ||
        b[2] != a[2] || b[3] != a[3] ||
        c[5][0] != b[0] || c[5][1] != b[1] || c[5][2] != (a[2] ^ signBit) || c[5][3] != (a[3] ^ signBit)) return 0;
    const auto ax = std::bit_cast<float>(a[0]), ay = std::bit_cast<float>(a[1]);
    const auto bx = std::bit_cast<float>(b[0]), by = std::bit_cast<float>(b[1]);
    unsigned best = 0;
    std::array<std::uint32_t, 2> residual{};
    std::uint64_t cost = std::numeric_limits<std::uint64_t>::max();
    for (unsigned predictor = 0; predictor < quadPredictors.size(); ++predictor) {
        const auto predicted = predictOffset(ax, ay, bx, by, predictor);
        const std::array candidate{zigzag(a[2] - predicted[0]), zigzag(a[3] - predicted[1])};
        const auto size = std::uint64_t{candidate[0]} + candidate[1];
        if (size < cost) {
            cost = size;
            best = predictor;
            residual = candidate;
        }
    }
    quads.push_back({zigzag(a[0] - state.x), zigzag(a[1] - state.y), zigzag(b[0] - a[0]), zigzag(b[1] - a[1]),
                     residual[0], residual[1], zigzag(a[4] - state.rgba), zigzag(a[7] - state.scale)});
    state = {b[0], b[1], a[4], a[7]};
    return static_cast<std::uint8_t>(1 + (line ? 0 : 4) + best);
}

// Writes the four distinct vertices of a quad and returns its six indices.
std::array<std::uint32_t, 6> decodeQuad(const QuadWords& words, std::uint8_t item, QuadState& state,
                                        Vertex* vertices, std::uint32_t base) {
    const auto ax = state.x + unzigzag(words[0]);
    const auto ay = state.y + unzigzag(words[1]);
    const auto bx = ax + unzigzag(words[2]);
    const auto by = ay + unzigzag(words[3]);
    const auto rgba = state.rgba + unzigzag(words[6]);
    const auto scale = state.scale + unzigzag(words[7]);
    state = {bx, by, rgba, scale};
    const auto code = static_cast<unsigned>(item - 1);
    const auto predicted = predictOffset(std::bit_cast<float>(ax), std::bit_cast<float>(ay),
                                         std::bit_cast<float>(bx), std::bit_cast<float>(by), code % 4);
    const auto ox = predicted[0] + unzigzag(words[4]);
    const auto oy = predicted[1] + unzigzag(words[5]);
    const auto vertex = [&](std::uint32_t x, std::uint32_t y, std::uint32_t sign) {
        return Vertex{std::bit_cast<float>(x), std::bit_cast<float>(y), std::bit_cast<float>(ox ^ sign),
                      std::bit_cast<float>(oy ^ sign), rgba, -1, 0, std::bit_cast<float>(scale)};
    };
    vertices[0] = vertex(ax, ay, 0);
    vertices[1] = vertex(ax, ay, signBit);
    vertices[2] = vertex(bx, by, 0);
    vertices[3] = vertex(bx, by, signBit);
    if (code < 4) return {base, base + 1, base + 2, base + 2, base + 1, base + 3};
    return {base, base + 1, base + 2, base + 1, base + 2, base + 3};
}

// Reuse allocation capacity across the bounded frames emitted by TileSpool.
struct TileEncoding {
    Payload payload;
    std::vector<std::uint32_t> slots, colors, indices, corners;
    std::vector<float> xs, ys;
    std::vector<Vertex> full;
    std::vector<std::uint16_t> narrow;
    std::vector<std::uint8_t> items;
    std::vector<QuadWords> quads;
};

TileHeader encodeTile(TileEncoding& scratch, const Tile& geometry, std::stop_token stop) {
    auto& [payload, slots, colors, indices, corners, xs, ys, full, narrow, items, quads] = scratch;
    payload.clear();
    xs.clear();
    ys.clear();
    colors.clear();
    full.clear();
    indices.clear();
    corners.clear();
    items.clear();
    quads.clear();
    const auto vertexCount = geometry.vertices.size();
    // Split the corners into quads and the remaining triangles, in drawing order.
    QuadState quad;
    for (std::size_t first = 0; first < vertexCount;) {
        if (first % 4096 < 6 && stop.stop_requested()) throw std::runtime_error("Chart preparation cancelled");
        if (first + 6 <= vertexCount) {
            if (const auto item = encodeQuad(geometry.vertices, first, quad, quads)) {
                items.push_back(item);
                first += 6;
                continue;
            }
        }
        items.push_back(triangleItem);
        for (std::size_t i = 0; i < 3; ++i) corners.push_back(static_cast<std::uint32_t>(first + i));
        first += 3;
    }
    // Each slot points back into the immutable tile. This avoids copying each
    // distinct vertex into a separately allocated hash node. The payload still
    // numbers plain and textured vertices in first-occurrence order.
    constexpr auto empty = std::numeric_limits<std::uint32_t>::max();
    const auto capacity = std::bit_ceil(corners.size() + corners.size() / 2 + 1);
    slots.assign(capacity, empty);
    // Full vertices are numbered after all plain ones; mark them until the count is known.
    constexpr std::uint32_t fullBit = 1U << 31U;
    indices.reserve(corners.size());
    for (const auto corner : corners) {
        if (indices.size() % 4096 == 0 && stop.stop_requested()) {
            throw std::runtime_error("Chart preparation cancelled");
        }
        const auto vertex = geometry.vertices[corner];
        const bool plain = plainSolid(vertex);
        const auto hash = plain
            ? BitsHash<3>{}({std::bit_cast<std::uint32_t>(vertex.x), std::bit_cast<std::uint32_t>(vertex.y), vertex.rgba})
            : BitsHash<8>{}(std::bit_cast<std::array<std::uint32_t, 8>>(vertex));
        auto slot = hash & (capacity - 1);
        while (slots[slot] != empty &&
               std::bit_cast<std::array<std::uint32_t, 8>>(geometry.vertices[corners[slots[slot]]]) !=
                   std::bit_cast<std::array<std::uint32_t, 8>>(vertex)) {
            slot = (slot + 1) & (capacity - 1);
        }
        if (slots[slot] != empty) {
            indices.push_back(indices[slots[slot]]);
            continue;
        }
        slots[slot] = static_cast<std::uint32_t>(indices.size());
        if (plain) {
            indices.push_back(static_cast<std::uint32_t>(xs.size()));
            xs.push_back(vertex.x);
            ys.push_back(vertex.y);
            colors.push_back(vertex.rgba);
        } else {
            indices.push_back(static_cast<std::uint32_t>(full.size()) | fullBit);
            full.push_back(vertex);
        }
    }
    const auto plainCount = static_cast<std::uint32_t>(xs.size());
    for (auto& index : indices) {
        if (index & fullBit) index = plainCount + (index & ~fullBit);
    }
    payload.putAll(xs);
    payload.putAll(ys);
    payload.putAll(colors);
    payload.putAll(full);
    if (plainCount + full.size() <= 0x10000U) {
        narrow.assign(indices.begin(), indices.end());
        payload.putAll(narrow);
    } else {
        payload.putAll(indices);
    }
    if (!quads.empty()) {
        payload.put(items.data(), items.size());
        payload.putPlanes(quads);
    }
    for (const auto& range : geometry.reliefRanges) {
        payload.put(ReliefRangeHeader{static_cast<std::uint32_t>(range.kind), range.firstVertex, range.vertexCount});
    }
    for (const auto& range : geometry.layoutRanges) {
        const auto flags = static_cast<std::uint32_t>(range.kind) | (range.movable ? movableFlag : 0U) |
            visibilityFlags(range.visibility);
        payload.put(LayoutRangeHeader{range.group, range.firstVertex, range.vertexCount, range.rank, flags});
        payload.put(encodeVisibility(range.visibility));
    }
    for (const auto& controller : geometry.visibilityControllers) {
        payload.put(ControllerHeader{controller.anchor, visibilityFlags(controller.visibility),
                                    visibilityFlags(controller.support)});
        payload.put(encodeVisibility(controller.visibility));
        payload.put(encodeVisibility(controller.support));
    }
    payload.putAll(geometry.featureRanges);
    return {geometry.origin, geometry.bounds, static_cast<std::uint32_t>(geometry.vertices.size()), geometry.order,
            geometry.maxMetersPerPixel, plainCount, static_cast<std::uint32_t>(full.size()),
            static_cast<std::uint32_t>(geometry.reliefRanges.size()),
            static_cast<std::uint32_t>(geometry.layoutRanges.size()),
            static_cast<std::uint32_t>(geometry.featureRanges.size()), geometry.layer, geometry.soundingUnit, {},
            standardTileScaleUpperBound(geometry), static_cast<std::uint32_t>(geometry.visibilityControllers.size()),
            static_cast<std::uint32_t>(quads.size())};
}

// Corners drawn from the indexed vertex dictionary rather than from quads.
std::uint64_t dictionaryCorners(const TileHeader& tile) {
    return tile.vertexCount - std::min<std::uint64_t>(tile.vertexCount, std::uint64_t{tile.quadCount} * 6);
}

std::uint64_t tileItems(const TileHeader& tile) {
    return tile.quadCount ? tile.quadCount + dictionaryCorners(tile) / 3 : 0;
}

std::size_t tilePayloadBytes(const TileHeader& tile) {
    const auto distinct = static_cast<std::uint64_t>(tile.plainCount) + tile.fullCount;
    const auto corners = dictionaryCorners(tile);
    if (!validTile(tile.origin, tile.bounds, tile.vertexCount, tile.maxMetersPerPixel) ||
        tile.vertexCount > maxCacheBytes / sizeof(Vertex) || tile.quadCount > tile.vertexCount / 6 ||
        (distinct == 0) != (corners == 0) || distinct > corners ||
        tile.reliefRangeCount > tile.vertexCount / 3 ||
        tile.layoutRangeCount > tile.vertexCount / 3 || tile.featureRangeCount > tile.vertexCount / 3 ||
        tile.controllerCount > tile.layoutRangeCount ||
        !(std::isfinite(tile.maxStandardMpp) && tile.maxStandardMpp >= 0) ||
        !validLayer(tile.layer, tile.soundingUnit) || tile.reserved != decltype(tile.reserved){}) {
        throw std::runtime_error("Invalid ENC render cache tile");
    }
    const bool narrow = distinct <= 0x10000U;
    return static_cast<std::size_t>(tile.plainCount) * 12 +
        static_cast<std::size_t>(tile.fullCount) * sizeof(Vertex) +
        static_cast<std::size_t>(corners) * (narrow ? sizeof(std::uint16_t) : sizeof(std::uint32_t)) +
        static_cast<std::size_t>(tileItems(tile)) + static_cast<std::size_t>(tile.quadCount) * sizeof(QuadWords) +
        static_cast<std::size_t>(tile.reliefRangeCount) * sizeof(ReliefRangeHeader) +
        static_cast<std::size_t>(tile.layoutRangeCount) * (sizeof(LayoutRangeHeader) + sizeof(VisibilityHeader)) +
        static_cast<std::size_t>(tile.controllerCount) * (sizeof(ControllerHeader) + 2 * sizeof(VisibilityHeader)) +
        static_cast<std::size_t>(tile.featureRangeCount) * sizeof(FeatureRange);
}

std::size_t tileResidentBytes(const TileHeader& tile) {
    const auto distinct = std::size_t{tile.plainCount} + tile.fullCount + std::size_t{tile.quadCount} * 4;
    return distinct * (tile.fullCount || tile.quadCount ? sizeof(Vertex) : sizeof(SolidVertex)) +
        tile.vertexCount * (distinct <= 65536 ? sizeof(std::uint16_t) : sizeof(std::uint32_t)) +
        static_cast<std::size_t>(tile.reliefRangeCount) * sizeof(ReliefRange) +
        static_cast<std::size_t>(tile.layoutRangeCount) * sizeof(LayoutRange) +
        static_cast<std::size_t>(tile.controllerCount) * sizeof(VisibilityController) +
        static_cast<std::size_t>(tile.featureRangeCount) * sizeof(FeatureRange);
}

bool intersectsPage(Bounds region, Bounds tile) {
    const auto shift = std::round((region.center().x - tile.center().x) / worldWidth) * worldWidth;
    tile.west += shift;
    tile.east += shift;
    return region.intersects(tile);
}

std::size_t tileWorkspaceBytes(const TileHeader& tile) {
    // Full vertices, indices and metadata decode into their final buffers.
    // Solid pages temporarily hold three component arrays. Pages with quads
    // also hold their item codes and dictionary indices until interleaved.
    // Only pure full pages can build instances while their indexed stream is still alive.
    if (tile.quadCount) {
        return tile.plainCount * sizeof(SolidVertex) + static_cast<std::size_t>(tileItems(tile)) +
            static_cast<std::size_t>(dictionaryCorners(tile)) * sizeof(std::uint32_t);
    }
    if (tile.plainCount) return tile.plainCount * sizeof(SolidVertex);
    if (tile.vertexCount % 6) return 0;
    const auto instances = tile.vertexCount / 6 * sizeof(GlyphInstance);
    const auto indexed = tile.fullCount * sizeof(Vertex) +
        tile.vertexCount * (tile.fullCount <= 65536 ? sizeof(std::uint16_t) : sizeof(std::uint32_t));
    return instances < indexed ? instances : 0;
}

void decodeTileRanges(Cursor& cursor, const TileHeader& tile, Tile& geometry);

// Interleave quads with the dictionary triangles in their stored drawing order.
void decodeQuadTile(Cursor& cursor, const TileHeader& tile, Tile& geometry, const std::vector<float>& xs,
                    const std::vector<float>& ys, const std::vector<std::uint32_t>& colors) {
    const auto plain = std::size_t{tile.plainCount};
    const auto distinct = plain + tile.fullCount;
    const auto total = distinct + std::size_t{tile.quadCount} * 4;
    std::vector<Vertex> vertices(total);
    cursor.takeBlocks(vertices.data() + plain, tile.fullCount);
    for (std::size_t i = 0; i < plain; ++i) vertices[i] = {xs[i], ys[i], 0, 0, colors[i]};
    const auto corners = static_cast<std::size_t>(dictionaryCorners(tile));
    std::vector<std::uint32_t> dictionary(corners);
    if (distinct <= 0x10000U) {
        const auto narrow = cursor.takeArray<std::uint16_t>(corners);
        std::ranges::copy(narrow, dictionary.begin());
    } else {
        dictionary = cursor.takeArray<std::uint32_t>(corners);
    }
    if (std::ranges::any_of(dictionary, [distinct](auto i) { return i >= distinct; })) {
        throw std::runtime_error("Invalid ENC render cache vertex index");
    }
    std::vector<std::uint8_t> items(static_cast<std::size_t>(tileItems(tile)));
    cursor.take(items.data(), items.size());
    const auto fill = [&]<class I>() {
        std::vector<I> indices;
        indices.reserve(tile.vertexCount);
        std::array<QuadWords, meshBlock> block;
        std::size_t buffered = 0, used = 0, quads = 0, triangles = 0;
        QuadState state;
        for (const auto item : items) {
            if (item == triangleItem) {
                if (triangles + 3 > corners) throw std::runtime_error("Invalid ENC render cache quad layout");
                for (std::size_t i = 0; i < 3; ++i) indices.push_back(static_cast<I>(dictionary[triangles + i]));
                triangles += 3;
                continue;
            }
            if (item > quadItems || quads == tile.quadCount) throw std::runtime_error("Invalid ENC render cache quad layout");
            if (used == buffered) {
                buffered = cursor.takePlanes(block, tile.quadCount - quads);
                used = 0;
            }
            const auto base = static_cast<std::uint32_t>(distinct + quads * 4);
            for (const auto index : decodeQuad(block[used++], item, state, vertices.data() + base, base)) {
                indices.push_back(static_cast<I>(index));
            }
            ++quads;
        }
        if (quads != tile.quadCount || triangles != corners) throw std::runtime_error("Invalid ENC render cache quad layout");
        geometry.vertices.indexed(std::move(vertices), std::move(indices));
    };
    if (total <= 0x10000U) fill.template operator()<std::uint16_t>();
    else fill.template operator()<std::uint32_t>();
}

void decodeTile(Cursor& cursor, const TileHeader& tile, Tile& geometry) {
    geometry.origin = tile.origin;
    geometry.bounds = tile.bounds;
    geometry.order = tile.order;
    geometry.maxMetersPerPixel = tile.maxMetersPerPixel;
    geometry.maxStandardMpp = tile.maxStandardMpp;
    geometry.layer = tile.layer;
    geometry.soundingUnit = tile.soundingUnit;
    const auto distinct = static_cast<std::uint64_t>(tile.plainCount) + tile.fullCount;
    const bool narrow = distinct <= 0x10000U;
    const auto xs = cursor.takeArray<float>(tile.plainCount);
    const auto ys = cursor.takeArray<float>(tile.plainCount);
    const auto colors = cursor.takeArray<std::uint32_t>(tile.plainCount);
    if (tile.quadCount) {
        decodeQuadTile(cursor, tile, geometry, xs, ys, colors);
        decodeTileRanges(cursor, tile, geometry);
        return;
    }
    // Decode mixed pages into their final allocation with plain vertices
    // first. Inserting a prefix later can double the reserved capacity.
    std::vector<Vertex> full;
    if (tile.fullCount) {
        full.resize(distinct);
        cursor.takeBlocks(full.data() + tile.plainCount, tile.fullCount);
        for (std::size_t i = 0; i < tile.plainCount; ++i) full[i] = {xs[i], ys[i], 0, 0, colors[i]};
    }
    const auto load = [&]<class I>() {
        auto indices = cursor.takeArray<I>(tile.vertexCount);
        if (std::ranges::any_of(indices, [distinct](auto i) { return i >= distinct; })) {
            throw std::runtime_error("Invalid ENC render cache vertex index");
        }
        if (!tile.fullCount) {
            std::vector<SolidVertex> solid(tile.plainCount);
            for (std::size_t i = 0; i < solid.size(); ++i) solid[i] = {xs[i], ys[i], colors[i]};
            geometry.vertices.indexed(std::move(solid), std::move(indices));
        } else {
            geometry.vertices.indexed(std::move(full), std::move(indices));
        }
    };
    if (narrow) load.template operator()<std::uint16_t>();
    else load.template operator()<std::uint32_t>();
    decodeTileRanges(cursor, tile, geometry);
}

void decodeTileRanges(Cursor& cursor, const TileHeader& tile, Tile& geometry) {
    geometry.reliefRanges.reserve(tile.reliefRangeCount);
    for (std::uint32_t i = 0; i < tile.reliefRangeCount; ++i) {
        const auto range = cursor.take<ReliefRangeHeader>();
        if (!validReliefKind(range.kind)) throw std::runtime_error("Invalid ENC relief feature kind");
        geometry.reliefRanges.push_back({static_cast<ReliefKind>(range.kind), range.firstVertex, range.vertexCount});
    }
    if (!validReliefRanges(geometry)) throw std::runtime_error("Invalid ENC relief vertex ranges");
    geometry.layoutRanges.reserve(tile.layoutRangeCount);
    for (std::uint32_t i = 0; i < tile.layoutRangeCount; ++i) {
        const auto range = cursor.take<LayoutRangeHeader>();
        if (range.reserved || (range.flags & reservedLayoutFlags)) {
            throw std::runtime_error("Invalid ENC annotation flags");
        }
        geometry.layoutRanges.push_back({range.group, range.firstVertex, range.vertexCount, range.rank,
            static_cast<LayoutKind>(range.flags & byteMask), (range.flags & movableFlag) != 0,
            decodeVisibility(cursor.take<VisibilityHeader>(), range.flags)});
    }
    geometry.visibilityControllers.reserve(tile.controllerCount);
    for (std::uint32_t i = 0; i < tile.controllerCount; ++i) {
        const auto controller = cursor.take<ControllerHeader>();
        if ((controller.flags | controller.supportFlags) & (reservedLayoutFlags | byteMask | movableFlag)) {
            throw std::runtime_error("Invalid ENC geometry controller flags");
        }
        geometry.visibilityControllers.push_back(
            {controller.anchor, decodeVisibility(cursor.take<VisibilityHeader>(), controller.flags),
             decodeVisibility(cursor.take<VisibilityHeader>(), controller.supportFlags)});
    }
    if (!validLayoutRanges(geometry)) throw std::runtime_error("Invalid ENC annotation vertex ranges");
    if (standardTileScaleUpperBound(geometry) != tile.maxStandardMpp) {
        throw std::runtime_error("Invalid ENC optional tile-scale bound");
    }
    geometry.featureRanges = cursor.takeArray<FeatureRange>(tile.featureRangeCount);
    if (!validFeatureRanges(geometry)) throw std::runtime_error("Invalid ENC pick vertex ranges");
}


template<typename T>
std::span<const std::uint8_t> asBytes(const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    return {reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)};
}

void checkCacheCancellation(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart preparation cancelled");
}

std::size_t decoderWorkspaceBytes(std::size_t payload) {
    // The accepted Zstd window is capped at 8 MiB, plus small codec and I/O buffers.
    return payload ? std::min<std::size_t>(payload, 8 * 1024 * 1024) + 512 * 1024 : 0;
}

ResourceReservation reserveDecoder(const ResourceManager* resources, std::size_t bytes, std::stop_token stop) {
    if (!resources || bytes == 0) return {};
    auto scratch = resources->reserve(ResourceKind::decompression, bytes, stop, currentJobPriority(),
                                      std::chrono::milliseconds(350));
    if (!scratch) throw ResourcePressure("Chart cache decoder");
    return std::move(*scratch);
}

class ChartReader {
    void claim(std::size_t bytes) {
        if (used_ > options_.residentLimit || bytes > options_.residentLimit - used_) {
            throw ChartPageTooLarge(options_.region ? "Visible ENC mesh page exceeds the residency budget" :
                                                      "Decoded ENC mesh exceeds the residency budget");
        }
        if (!resident_.tryGrow(bytes)) throw ResourcePressure("Decoded chart residency");
        used_ += bytes;
    }

    ChartCacheRead options_;
    const ResourceManager* resources_;
    std::size_t tileCount_;
    ResourceReservation resident_;
    std::size_t used_{sizeof(Chart)};

public:
    ChartReader(const ChartHeader& header, ChartCacheRead options, const ResourceManager* resources)
        : options_(options), resources_(resources), tileCount_(header.tileCount) {
        if (resources_) {
            auto charge = resources_->tryReserve(ResourceKind::completedResult, sizeof(Chart));
            if (!charge) throw ResourcePressure("Decoded chart residency");
            resident_ = std::move(*charge);
        }
        chart.bounds = header.bounds;
        chart.compilationScale = header.compilationScale;
        chart.usageBand = header.usageBand;
        chart.rejected = header.rejected;
        if (header.safetyFlags & safetySettingsStored) {
            chart.safetyPortrayal = CellSafetyPortrayal{header.safetyDepth, header.requestedContour,
                header.safetyFlags & safetyContourFound ? std::optional{header.effectiveContour} : std::nullopt};
        }
        claim(header.nameBytes);
        chart.name.resize(header.nameBytes);
    }

    void reserveTiles(std::size_t count) {
        claim(count * sizeof(Tile));
        chart.tiles.reserve(count);
    }

    void append(const TileHeader& tile, Cursor& cursor) {
        claim(tileResidentBytes(tile));
        auto& geometry = chart.tiles.emplace_back();
        decodeTile(cursor, tile, geometry);
        // Do not split glyphs across independently hidden/movable ranges.
        const auto aligned = [](const auto& r) { return !(r.firstVertex % 6 || r.vertexCount % 6); };
        if (!tile.plainCount && std::ranges::all_of(geometry.layoutRanges, aligned) &&
            std::ranges::all_of(geometry.featureRanges, aligned) &&
            std::ranges::all_of(geometry.reliefRanges, aligned)) {
            const auto before = geometry.vertices.capacityBytes();
            geometry.vertices.tryGlyphs();
            used_ -= before - geometry.vertices.capacityBytes();
            if (resources_) resident_.shrink(used_);
        }
    }

    void setPageRegion(Bounds region) { options_.region = region; }

    Chart finish(bool hasCoverageTiles) {
        if (!options_.metadataOnly && options_.region && chart.tiles.size() != tileCount_) {
            chart.meshPage = ChartMeshPage{*options_.region, hasCoverageTiles};
        }
        if (resources_) chart.managedMemory = std::make_shared<ResourceReservation>(std::move(resident_));
        return std::move(chart);
    }

    Chart chart;
};

void recordFrame(ChartCacheRead options, const FileHeader& file) {
    if (options.statistics) {
        options.statistics->compressedBytesRead += file.frameBytes;
        ++options.statistics->tileFramesRead;
    }
}

std::size_t directorySize(const ChartHeader& header) {
    return header.nameBytes +
           static_cast<std::size_t>(header.tileCount) * sizeof(PageEntry) + sizeof(std::uint64_t);
}

struct FrameLocation {
    PageEntry entry;
    std::size_t offset;
};

// Walk the compressed frames in order while stdio walks the directory. Both
// cursors refer to the same open file even if the cache is atomically replaced.
class FrameVerifier {
public:
    FrameVerifier(int descriptor, std::size_t end, std::stop_token stop)
        : descriptor_(descriptor), end_(end), stop_(stop) {}

    bool verify(const PageEntry& entry) {
        Xxh64 checksum;
        checksum.add(&entry, sizeof(entry));
        for (auto remaining = static_cast<std::size_t>(entry.frame.frameBytes); remaining;) {
            const auto bytes = take(remaining);
            if (bytes.empty()) return false;
            checksum.add(bytes.data(), bytes.size());
            remaining -= bytes.size();
        }
        std::uint64_t trailer{};
        auto remaining = std::as_writable_bytes(std::span(&trailer, 1));
        while (!remaining.empty()) {
            const auto bytes = take(remaining.size());
            if (bytes.empty()) return false;
            std::memcpy(remaining.data(), bytes.data(), bytes.size());
            remaining = remaining.subspan(bytes.size());
        }
        return trailer == checksum.value();
    }

private:
    std::span<const std::uint8_t> take(std::size_t count) {
        if (available_.empty() && !refill()) return {};
        const auto bytes = available_.first(std::min(count, available_.size()));
        available_ = available_.subspan(bytes.size());
        return bytes;
    }

    bool refill() {
        const auto count = std::min(end_ - next_, buffer_.size());
        if (!count) return false;
        std::ptrdiff_t bytes;
        do {
            checkCacheCancellation(stop_);
            bytes = chart::platform::pread(descriptor_, buffer_.data(), count, static_cast<chart::platform::Offset>(next_));
        } while (bytes < 0 && errno == EINTR);
        if (bytes <= 0) return false;
        const auto size = static_cast<std::size_t>(bytes);
        next_ += size;
        available_ = std::span(buffer_).first(size);
        return true;
    }

    int descriptor_;
    std::size_t end_;
    std::stop_token stop_;
    std::size_t next_{meshFramesOffset};
    std::array<std::uint8_t, 64 * 1024> buffer_;
    std::span<const std::uint8_t> available_;
};

Chart readPaged(std::FILE& input, const ResourceManager* resources, std::stop_token stop,
                ChartCacheRead options) {
    const auto fail = [] { throw std::runtime_error("Invalid ENC mesh page directory or file length"); };
    const auto descriptor = ::fileno(&input);
    chart::platform::FileInfo info{};
    if (chart::platform::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) fail();
    const auto fileEnd = static_cast<std::uint64_t>(info.st_size);
    ChartHeader header{};
    if (!readBytes(input, &header, sizeof(header)) || !validHeader(header)) fail();
    const auto directoryBytes = directorySize(header);
    if (meshFramesOffset + directoryBytes > fileEnd || fileEnd > std::numeric_limits<std::size_t>::max()) fail();
    const auto directoryOffset = static_cast<std::size_t>(fileEnd) - directoryBytes;
    if (chart::platform::fseeko(&input, static_cast<chart::platform::Offset>(directoryOffset), SEEK_SET) != 0) fail();
    ChartReader reader(header, options, resources);
    if (!readBytes(input, reader.chart.name.data(), reader.chart.name.size())) fail();

    Xxh64 checksum;
    checksum.add(pageMagic.data(), pageMagic.size());
    checksum.add(&header, sizeof(header));
    checksum.add(reader.chart.name.data(), reader.chart.name.size());

    auto workspace = options.preparation ? std::move(*options.preparation) : ResourceReservation{};
    workspace.reclassify(ResourceKind::decompression);
    std::vector<FrameLocation> selected;
    const auto reserveDirectory = [&](std::size_t count) {
        const auto bytes = count * sizeof(FrameLocation);
        if (resources && bytes > workspace.bytes()) {
            if (workspace.bytes()) {
                if (!workspace.tryGrow(bytes - workspace.bytes())) throw ResourcePressure("ENC mesh page directory");
            } else {
                auto charge = resources->tryReserve(ResourceKind::decompression, bytes);
                if (!charge) throw ResourcePressure("ENC mesh page directory");
                workspace = std::move(*charge);
            }
        }
        selected.reserve(count);
    };
    if (!options.region && !options.metadataOnly) reserveDirectory(header.tileCount);

    // Keep the ordinary page as the guaranteed minimum. The directory
    // gives the cost of a wider pan/zoom page without decoding it twice.
    auto margin = options.panMarginBytes;
    auto region = options.region;
    if (region && margin) {
        const auto dx = (region->east - region->west) / 3;
        const auto dy = (region->north - region->south) / 3;
        region = Bounds{region->west - dx, region->south - dy, region->east + dx, region->north + dy};
    }
    std::size_t offset = meshFramesOffset;
    std::size_t remainingPayload = maxCacheBytes - sizeof(ChartHeader) - header.nameBytes;
    std::size_t remainingFrames = maxCacheBytes;
    std::size_t largestPayload = 0;
    std::size_t largestTileWorkspace = 0;
    std::size_t triangles = 0;
    bool hasCoverageTiles = false;
    auto verifier = options.verifyFrames ? std::make_unique<FrameVerifier>(descriptor, directoryOffset, stop) : nullptr;
    bool framesValid = true;
    for (std::uint32_t i = 0; i < header.tileCount; ++i) {
        checkCacheCancellation(stop);
        PageEntry entry{};
        if (!readBytes(input, &entry, sizeof(entry))) fail();
        checksum.add(&entry, sizeof(entry));
        const auto payload = tilePayloadBytes(entry.tile);
        if (entry.frame.payloadBytes != payload || payload + sizeof(TileHeader) > remainingPayload ||
            entry.frame.frameBytes == 0 || entry.frame.frameBytes > remainingFrames) fail();
        remainingPayload -= payload + sizeof(TileHeader);
        remainingFrames -= entry.frame.frameBytes;
        hasCoverageTiles |= entry.tile.order == coverageTileOrder;
        triangles += entry.tile.vertexCount / 3;
        if (region && options.panMarginBytes && !options.metadataOnly &&
            intersectsPage(*region, entry.tile.bounds) && !intersectsPage(*options.region, entry.tile.bounds)) {
            const auto extra = sizeof(Tile) + tileResidentBytes(entry.tile);
            if (extra > margin) {
                region = options.region;
                options.panMarginBytes = 0;
                std::erase_if(selected, [&](const auto& location) {
                    return !intersectsPage(*region, location.entry.tile.bounds);
                });
                largestTileWorkspace = largestPayload = 0;
                for (const auto& kept : selected) {
                    largestPayload = std::max(largestPayload, static_cast<std::size_t>(kept.entry.frame.payloadBytes));
                    largestTileWorkspace = std::max(largestTileWorkspace, tileWorkspaceBytes(kept.entry.tile));
                }
            } else {
                margin -= extra;
            }
        }
        if (!options.metadataOnly && (!region || intersectsPage(*region, entry.tile.bounds))) {
            if (selected.size() == selected.capacity()) {
                reserveDirectory(std::min<std::size_t>(header.tileCount, std::max<std::size_t>(1, selected.capacity() * 2)));
            }
            selected.push_back({entry, offset});
            largestPayload = std::max(largestPayload, payload);
            largestTileWorkspace = std::max(largestTileWorkspace, tileWorkspaceBytes(entry.tile));
        }
        offset += static_cast<std::size_t>(entry.frame.frameBytes) + sizeof(std::uint64_t);
        if (offset > directoryOffset) fail();
        if (verifier && framesValid) {
            framesValid = verifier->verify(entry);
            if (framesValid) recordFrame(options, entry.frame);
        }
    }
    std::uint64_t trailer{};
    if (!readBytes(input, &trailer, sizeof(trailer)) ||
        trailer != checksum.value() || offset != directoryOffset) fail();

    if (!framesValid) throw std::runtime_error("ENC render cache frame checksum mismatch");
    if (options.metadataOnly) {
        reader.chart.geometryCounts = ChartGeometryCounts{header.tileCount, triangles};
        return reader.finish(hasCoverageTiles);
    }
    if (region) reader.setPageRegion(*region);
    // The frame directory, reusable decoder and one tile's arrays can coexist.
    // Apply the inherited charge first so only the excess needs admission.
    const auto required = selected.capacity() * sizeof(FrameLocation) +
                          decoderWorkspaceBytes(largestPayload) + largestTileWorkspace;
    workspace.shrink(required);
    reader.reserveTiles(selected.size());
    auto working = reserveDecoder(resources, required - workspace.bytes(), stop);
    const Decoder decoder(selected.empty() ? nullptr : ZSTD_createDStream(), ZSTD_freeDStream);
    auto next = static_cast<std::size_t>(fileEnd);
    for (const auto& location : selected) {
        checkCacheCancellation(stop);
        if (location.offset != next && chart::platform::fseeko(&input, static_cast<chart::platform::Offset>(location.offset), SEEK_SET) != 0) fail();
        Xxh64 frameChecksum;
        frameChecksum.add(&location.entry, sizeof(location.entry));
        Cursor cursor(input, location.entry.frame, frameChecksum, decoder.get(), stop);
        reader.append(location.entry.tile, cursor);
        cursor.finish();
        recordFrame(options, location.entry.frame);
        next = location.offset + location.entry.frame.frameBytes + sizeof(std::uint64_t);
    }
    return reader.finish(hasCoverageTiles);
}

void validateTileForWrite(const Tile& geometry) {
    if (!validTile(geometry.origin, geometry.bounds, geometry.vertices.size(), geometry.maxMetersPerPixel) ||
        geometry.vertices.size() > maxCacheBytes / sizeof(Vertex) ||
        !validVertices(geometry.vertices) || !validReliefRanges(geometry) || !validLayoutRanges(geometry) ||
        !validFeatureRanges(geometry) || !validLayer(geometry.layer, geometry.soundingUnit)) {
        throw std::runtime_error("Cannot cache invalid ENC tile");
    }
}

} // namespace

Chart readCache(const fs::path& path, const ResourceManager* resources, std::stop_token stop, ChartCacheRead options) {
    if (options.statistics) *options.statistics = {};
    if (options.region && !options.region->valid()) throw std::invalid_argument("Invalid ENC mesh page region");
    checkCacheCancellation(stop);
    const auto input = openCacheReadStream(path);
    std::array<char, pageMagic.size()> magic{};
    if (!readBytes(*input, magic.data(), magic.size()) || magic != pageMagic) {
        throw std::runtime_error("Unsupported or truncated ENC render cache");
    }
    return readPaged(*input, resources, stop, options);
}

struct ChartCacheWriter::Impl {
    Impl(const fs::path& path, std::stop_token token, const ResourceManager* resources)
        : stop(token), mesh(path), output(mesh.path(), std::ios::binary) {
        checkCacheCancellation(stop);
        directory.exceptions(std::ios::failbit | std::ios::badbit);
        output.exceptions(std::ios::failbit | std::ios::badbit);
        if (resources) {
            auto charge = resources->tryReserve(ResourceKind::disk, meshFramesOffset);
            if (!charge) throw ResourcePressure("ENC mesh staging disk space");
            disk = std::move(*charge);
        }
        // The directory follows the frames. Reserving the fixed header lets
        // each frame go straight to its destination in the staged file.
        output.seekp(meshFramesOffset);
    }

    static void write(std::ostream& output, std::span<const std::uint8_t> bytes) {
        serde::write(output, bytes);
    }

    void appendDirectory(std::size_t size, Xxh64& checksum) {
        if (!directoryFile) {
            const auto bytes = std::span(directoryBuffer).first(size);
            write(output, bytes);
            checksum.add(bytes.data(), size);
            return;
        }
        directory.close();
        std::ifstream input(directoryFile->path(), std::ios::binary);
        input.exceptions(std::ios::failbit | std::ios::badbit);
        serde::StreamReader reader(input, size);
        while (size) {
            checkCacheCancellation(stop);
            const auto count = std::min(directoryBuffer.size(), size);
            reader.read(std::span(directoryBuffer).first(count));
            write(output, std::span(directoryBuffer).first(count));
            checksum.add(directoryBuffer.data(), count);
            size -= count;
        }
        reader.finish();
    }

    void append(const Tile& geometry) {
        checkCacheCancellation(stop);
        if (!output.is_open()) throw std::logic_error("Cannot append to a finished ENC mesh");
        if (tileCount == maxTiles) throw std::runtime_error("ENC render cache has too many tiles");
        validateTileForWrite(geometry);
        const auto tile = encodeTile(encoding, geometry, stop);
        const auto data = encoding.payload.bytes();
        const auto recordBytes = data.size() + sizeof(tile);
        if (recordBytes > maxCacheBytes - payloadBytes) {
            throw std::runtime_error("ENC render cache exceeds 512 MiB per cell");
        }
        if (!encoder) throw std::runtime_error("Cannot allocate ENC cache encoder");
        compressed.resize(ZSTD_compressBound(data.size()));
        const auto bytes = ZSTD_compressCCtx(encoder.get(), compressed.data(), compressed.size(),
                                             data.data(), data.size(), 1);
        if (ZSTD_isError(bytes)) {
            throw std::runtime_error(std::string("Cannot compress ENC tile: ") + ZSTD_getErrorName(bytes));
        }
        const auto frame = std::span(compressed).first(bytes);
        if (frame.size() > maxCacheBytes - frameBytes) {
            throw std::runtime_error("Compressed ENC cache exceeds 512 MiB per cell");
        }
        const PageEntry entry{tile, {data.size(), frame.size()}};
        if (!disk.tryGrow(sizeof(entry) + frame.size() + sizeof(std::uint64_t))) {
            throw ResourcePressure("ENC mesh staging disk space");
        }
        Xxh64 checksum;
        checksum.add(&entry, sizeof(entry));
        checksum.add(frame.data(), frame.size());
        // Most cells fit in the same 64 KiB used for copying the directory.
        // Spill once for larger cells without changing the on-disk format.
        const auto offset = static_cast<std::size_t>(tileCount) * sizeof(entry);
        if (offset + sizeof(entry) <= directoryBuffer.size()) {
            std::memcpy(directoryBuffer.data() + offset, &entry, sizeof(entry));
        } else {
            if (!directoryFile) {
                directoryFile.emplace(mesh.path());
                directory.open(directoryFile->path(), StagedFile::streamMode);
                write(directory, std::span(directoryBuffer).first(offset));
            }
            write(directory, asBytes(entry));
        }
        write(output, frame);
        write(output, asBytes(checksum.value()));
        payloadBytes += recordBytes;
        frameBytes += frame.size();
        ++tileCount;
    }

    void finish(const Chart& chart) {
        checkCacheCancellation(stop);
        if (chart.meshPage) throw std::invalid_argument("Cannot persist an incomplete ENC mesh page as a chart");
        if (chart.name.size() > maxNameBytes) throw std::runtime_error("ENC render cache metadata exceeds size limits");
        ChartHeader header{chart.bounds, chart.compilationScale, chart.usageBand,
                           static_cast<std::uint32_t>(chart.name.size()), tileCount, chart.rejected, 0, 0, 0, 0};
        if (const auto& safety = chart.safetyPortrayal) {
            header.safetyDepth = safety->depth;
            header.requestedContour = safety->requestedContour;
            header.effectiveContour = safety->effectiveContour.value_or(0);
            header.safetyFlags = safetySettingsStored | (safety->effectiveContour ? safetyContourFound : 0);
        }
        if (!validHeader(header)) throw std::runtime_error("Cannot cache invalid or empty ENC geometry");
        if (payloadBytes > maxCacheBytes - sizeof(header) - header.nameBytes) {
            throw std::runtime_error("ENC render cache exceeds 512 MiB per cell");
        }
        if (!disk.tryGrow(directorySize(header))) {
            throw ResourcePressure("ENC mesh publication disk space");
        }
        Xxh64 checksum;
        const auto writeDirectory = [&](std::span<const std::uint8_t> bytes) {
            write(output, bytes);
            checksum.add(bytes.data(), bytes.size());
        };
        const auto endOfFrames = output.tellp();
        output.seekp(0);
        writeDirectory(asBytes(pageMagic));
        writeDirectory(asBytes(header));
        output.seekp(endOfFrames);
        writeDirectory({reinterpret_cast<const std::uint8_t*>(chart.name.data()), chart.name.size()});
        appendDirectory(static_cast<std::size_t>(tileCount) * sizeof(PageEntry), checksum);
        write(output, asBytes(checksum.value()));
        output.close();
        // The generation publisher synchronizes this artifact before activating it.
        checkCacheCancellation(stop);
        mesh.publish();
    }

    std::stop_token stop;
    ResourceReservation disk;
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> encoder{ZSTD_createCCtx(), ZSTD_freeCCtx};
    std::vector<std::uint8_t> compressed;
    TileEncoding encoding;
    std::array<std::uint8_t, 64 * 1024> directoryBuffer;
    std::optional<StagedFile> directoryFile;
    StagedFile mesh;
    std::ofstream directory, output;
    std::size_t payloadBytes{};
    std::size_t frameBytes{};
    std::uint32_t tileCount{};
};

ChartCacheWriter::ChartCacheWriter(const fs::path& path, std::stop_token stop, const ResourceManager* resources)
    : impl_(std::make_unique<Impl>(path, stop, resources)) {}

ChartCacheWriter::~ChartCacheWriter() = default;

void ChartCacheWriter::append(const Tile& tile) {
    impl_->append(tile);
}

void ChartCacheWriter::finish(const Chart& chart) {
    impl_->finish(chart);
}

void writeCache(const fs::path& path, const Chart& chart, std::stop_token stop) {
    if (chart.meshPage) throw std::invalid_argument("Cannot persist an incomplete ENC mesh page as a chart");
    ChartCacheWriter writer(path, stop);
    for (const auto& tile : chart.tiles) writer.append(tile);
    writer.finish(chart);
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
    if (!(input >> count) || !validView(view) || count > maxNoaaSessionCells) {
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
    if (!validView(session.view) || session.cells.size() > maxNoaaSessionCells) {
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
