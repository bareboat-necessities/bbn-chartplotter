/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/renderer.hpp"
#include "facade/include/chart_api/chart/adapters/vulkan.hpp"
#include "render/overlay_scene.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/world_coastline.hpp"
#include "core/coordinates.hpp"
#include "core/navigation.hpp"
#include "core/raster_sampling.hpp"
#include "portrayal/palette.hpp"
#include "terrain/height_tile.hpp"
#include "terrain/terrain_lod.hpp"
#include "terrain/terrain_trace.hpp"
#include "render/screen_layout.hpp"
#include "scheduler/resource_manager.hpp"

#include <SDL.h>
#include <SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstring>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

// Every frame of a pan replaces dozens of small textures, such as the labels of
// the grid. Windows allocates and frees the memory of each one in the kernel, so
// keep it for the next textures there. Define this as 1 to test it elsewhere.
#ifndef CHART_API_RECYCLE_GPU_MEMORY
#ifdef _WIN32
#define CHART_API_RECYCLE_GPU_MEMORY 1
#else
#define CHART_API_RECYCLE_GPU_MEMORY 0
#endif
#endif

namespace chart {
namespace render_detail {

inline constexpr auto waitForever = std::numeric_limits<std::uint64_t>::max();
inline constexpr std::size_t framesInFlight = 2;
inline constexpr VkDeviceSize mebibyte = 1024U * 1024;
inline constexpr VkDeviceSize pageBytes = 2 * mebibyte;
inline constexpr VkDeviceSize basemapBufferBytes = 512 * 1024;
inline constexpr VkDeviceSize inactiveRasterTileBytes = 32 * mebibyte;
inline constexpr double reliefBuoyGroundLimit = 4.0;
inline constexpr std::size_t maxOptionalAnnotations = 65'536;
inline constexpr std::size_t noAnnotation = std::numeric_limits<std::size_t>::max();
inline constexpr VkFormat textureFormat = VK_FORMAT_R8G8B8A8_UNORM;

inline void check(VkResult result, const char* operation) {
    if (result == VK_ERROR_DEVICE_LOST) throw std::runtime_error("VK_ERROR_DEVICE_LOST");
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " failed (VkResult " +
                                 std::to_string(result) + ")");
    }
}

template<class T>
inline T vkInfo(VkStructureType type) {
    T info{};
    info.sType = type;
    return info;
}

constexpr bool srgbFormat(VkFormat format) {
    return format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_R8G8B8A8_SRGB ||
           format == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

constexpr bool bgraFormat(VkFormat format) {
    return format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
}

constexpr bool snapshotFormat(VkFormat format) {
    return bgraFormat(format) || format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB ||
           format == VK_FORMAT_A8B8G8R8_UNORM_PACK32 || format == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

struct QueueFamilies {
    std::uint32_t graphics;
    std::uint32_t present;
};

#if CHART_API_RECYCLE_GPU_MEMORY
// Memory of released textures and buffers, by size and type. Its owners release
// it only after the GPU has finished with it, as for vkFreeMemory.
class IdleGpuMemory {
public:
    struct Block {
        VkDeviceMemory memory{};
        VkDeviceSize bytes{};
        std::uint32_t type{};
        std::byte* mapped{}; // Mapped once, for as long as the memory exists.
    };
    static constexpr VkDeviceSize maxBytes = 64 * mebibyte;
    static constexpr std::size_t maxBlocks = 256;
    // Labels differ by a few pixels. Whole steps let one replace another. The
    // budget still counts the size that the texture or buffer asked for.
    static constexpr VkDeviceSize step = 64 * 1024;

    static constexpr VkDeviceSize rounded(VkDeviceSize bytes) { return (bytes + step - 1) / step * step; }

    IdleGpuMemory() { blocks_.reserve(maxBlocks); }

    std::optional<Block> take(VkDeviceSize bytes, std::uint32_t type, bool mapped) {
        // The newest match is the most likely one to be resident.
        for (auto item = blocks_.rbegin(); item != blocks_.rend(); ++item) {
            if (item->bytes != bytes || item->type != type || (item->mapped != nullptr) != mapped) continue;
            const auto block = *item;
            blocks_.erase(std::next(item).base());
            bytes_ -= block.bytes;
            return block;
        }
        return std::nullopt;
    }

    void keep(VkDevice device, const Block& block) noexcept {
        if (block.bytes > maxBytes) {
            vkFreeMemory(device, block.memory, nullptr);
            return;
        }
        trim(device, maxBytes - block.bytes, maxBlocks - 1);
        blocks_.push_back(block);
        bytes_ += block.bytes;
    }

    // Free the oldest blocks until the rest fit.
    void trim(VkDevice device, VkDeviceSize bytes, std::size_t blocks = maxBlocks) noexcept {
        auto kept = blocks_.begin();
        for (; kept != blocks_.end() &&
               (bytes_ > bytes || static_cast<std::size_t>(blocks_.end() - kept) > blocks); ++kept) {
            vkFreeMemory(device, kept->memory, nullptr);
            bytes_ -= kept->bytes;
        }
        blocks_.erase(blocks_.begin(), kept);
    }

    [[nodiscard]] bool empty() const { return blocks_.empty(); }

private:
    std::vector<Block> blocks_;
    VkDeviceSize bytes_{};
};

// Where the memory of a texture or buffer returns to.
struct GpuMemoryOwner {
    IdleGpuMemory* idle{};
    VkDeviceSize bytes{};
    std::uint32_t type{};

    void release(VkDevice device, VkDeviceMemory memory, std::byte* mapped = nullptr) const noexcept {
        if (idle && memory) idle->keep(device, {memory, bytes, type, mapped});
        else vkFreeMemory(device, memory, nullptr);
    }
};
#endif

struct Buffer {
    VkDevice device{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    std::byte* mapped{};
    VkDeviceSize capacity{};
    ResourceReservation reservation;
#if CHART_API_RECYCLE_GPU_MEMORY
    GpuMemoryOwner owner;
#endif

    Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer() { reset(); }

    void reset() {
        if (!device) {
            return;
        }
#if CHART_API_RECYCLE_GPU_MEMORY
        vkDestroyBuffer(device, buffer, nullptr);
        owner.release(device, memory, mapped);
        owner = {};
#else
        if (mapped) {
            vkUnmapMemory(device, memory);
        }
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
#endif
        device = {};
        buffer = {};
        memory = {};
        mapped = nullptr;
        capacity = 0;
        reservation.reset();
    }

    void swap(Buffer& other) noexcept {
        std::swap(device, other.device);
        std::swap(buffer, other.buffer);
        std::swap(memory, other.memory);
        std::swap(mapped, other.mapped);
        std::swap(capacity, other.capacity);
        std::swap(reservation, other.reservation);
#if CHART_API_RECYCLE_GPU_MEMORY
        std::swap(owner, other.owner);
#endif
    }
};

enum class BufferPurpose { geometry, overlay, radar, terrainIndex, upload, readback, uniform };

class GpuBudgetExceeded : public std::exception {
public:
    explicit GpuBudgetExceeded(const char* operation = "Vulkan managed memory budget exhausted") noexcept
        : operation_(operation) {}
    const char* what() const noexcept override { return operation_; }

private:
    const char* operation_;
};

inline bool gpuMemoryExhausted(VkResult result) {
    return result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY;
}

inline void checkGpuAllocation(VkResult result, const char* operation) {
    if (gpuMemoryExhausted(result)) throw GpuBudgetExceeded(operation);
    check(result, operation);
}

inline ResourceReservation reserveGpu(const RendererOptions& options, ResourceKind kind, VkDeviceSize bytes,
                               Priority priority = currentJobPriority()) {
    if (!options.resources) return {};
    if (bytes > std::numeric_limits<std::size_t>::max()) throw GpuBudgetExceeded{};
    auto reservation = options.resources->tryReserve(kind, static_cast<std::size_t>(bytes), priority);
    if (!reservation) throw GpuBudgetExceeded{};
    return std::move(*reservation);
}

struct PickAlpha {
    VkExtent2D extent{};
    ResourceReservation reservation;
    std::vector<std::uint8_t> texels;
    bool opaque{};

    [[nodiscard]] double sample(double u, double v) const {
        return opaque ? 255 : sampledAlpha(extent, u, v, [&](std::size_t index) { return texels[index]; });
    }
};

// The last of the channels of each pixel is its opacity.
inline std::shared_ptr<const PickAlpha> makePickAlpha(VkExtent2D extent, std::span<const std::uint8_t> image,
                                               const RendererOptions& options, ResourceKind kind,
                                               std::size_t channels = 4) {
    const auto pixels = image.size() / channels;
    if (!pixels) return {};
    auto alpha = std::make_shared<PickAlpha>();
    alpha->extent = extent;
    alpha->opaque = true;
    for (std::size_t i = channels - 1; i < image.size(); i += channels) {
        if (image[i] != 255) {
            alpha->opaque = false;
            break;
        }
    }
    if (!alpha->opaque) {
        if (options.resources) {
            auto reserved = options.resources->tryReserve(kind, pixels, Priority::visibleChart);
            if (!reserved) return {};
            alpha->reservation = std::move(*reserved);
        }
        alpha->texels.resize(pixels);
        for (std::size_t i = 0; i < pixels; ++i) alpha->texels[i] = image[channels * i + channels - 1];
    }
    return alpha;
}

struct TextureDescriptorPool {
    VkDevice device;
    VkDescriptorPool handle{};

    explicit TextureDescriptorPool(VkDevice owner) : device(owner) {}
    TextureDescriptorPool(const TextureDescriptorPool&) = delete;
    TextureDescriptorPool& operator=(const TextureDescriptorPool&) = delete;
    ~TextureDescriptorPool() { vkDestroyDescriptorPool(device, handle, nullptr); }
};

struct Texture {
    VkDevice device;
    VkImage image{};
    VkDeviceMemory memory{};
#if CHART_API_RECYCLE_GPU_MEMORY
    GpuMemoryOwner owner;
#endif
    ResourceReservation reservation;
    VkImageView view{};
    VkDescriptorPool descriptors{};
    VkDescriptorSet descriptor{};
    std::shared_ptr<TextureDescriptorPool> sharedDescriptors;
    VkExtent2D extent{};
    std::shared_ptr<const PickAlpha> pickAlpha;
    // Validate the original ownership generation before reusing a raw-address
    // cache key. A newly allocated image can occupy a retired image's address.
    std::weak_ptr<const OverlayImage> overlaySource;
    // A cached raster is owned by its tile or by a legacy single-image chart.
    std::optional<std::weak_ptr<const void>> rasterSource;
    bool rasterOpaque{};
    bool rasterFiltered{};
    Bounds bounds;
    Buffer staging;
    SymbolAtlas::WaterPattern waterPattern{};
    // The token colors of a symbol atlas's palette, written once.
    Buffer palette;
    std::uint64_t uploadSerial{};
    std::uint64_t lastUse{};

    [[nodiscard]] bool rasterSourceExpired() const { return rasterSource && rasterSource->expired(); }

    explicit Texture(VkDevice owner) : device(owner) {}
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    ~Texture() {
        if (sharedDescriptors && descriptor) vkFreeDescriptorSets(device, sharedDescriptors->handle, 1, &descriptor);
        vkDestroyDescriptorPool(device, descriptors, nullptr);
        vkDestroyImageView(device, view, nullptr);
        vkDestroyImage(device, image, nullptr);
#if CHART_API_RECYCLE_GPU_MEMORY
        owner.release(device, memory);
#else
        vkFreeMemory(device, memory, nullptr);
#endif
    }
};

struct Shader {
    VkDevice device;
    VkShaderModule module{};

    Shader(VkDevice owner, std::span<const std::uint32_t> code) : device(owner) {
        auto info = vkInfo<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        info.codeSize = code.size_bytes();
        info.pCode = code.data();
        check(vkCreateShaderModule(device, &info, nullptr, &module), "Vulkan shader creation");
    }
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;
    ~Shader() { vkDestroyShaderModule(device, module, nullptr); }
};

struct Page {
    Buffer geometry;
    VkDeviceSize used{};
    std::uint64_t lastUse{};
    std::vector<const Tile*> tiles;
    bool basemap{};
};

struct ResidentTile {
    Page* page{};
    VkDeviceSize byteOffset{};
    std::uint32_t pageIndex{};
};

struct VisibleTile {
    const Tile* tile{};
    double shift{};
    std::uint32_t firstVertex{};
    std::uint32_t vertexCount{};
    ResidentTile geometry;
    Point layoutOffset{};
    std::optional<std::size_t> chartIndex{};
    float glyphScale{1};
    bool aboveCoverage{}; // Stands in for the same aid on a finer chart above.
    bool chartText{}, lightFigure{};
};

struct BasemapDrawGroup {
    std::size_t end{};
    const Chart* geometry{};
    bool target{};
};

struct BlockedBasemapUpload {
    std::size_t headroom{};
    std::uint64_t completed{}, frame{};
    VkDeviceSize reusableBytes{std::numeric_limits<VkDeviceSize>::max()};
};

using RasterTextureKey = std::variant<const Chart*, const ChartRasterTile*>;
using RasterTextureCache = std::unordered_map<RasterTextureKey, std::unique_ptr<Texture>>;

struct ChartRasterDraw {
    const Chart* chart;
    std::shared_ptr<const ChartRasterTile> tile;
    Texture* texture{};
    std::shared_ptr<const Chart> retainedChart{};
    std::optional<Bounds> retainedBounds{};

    [[nodiscard]] RasterTextureKey key() const {
        if (tile) return tile.get();
        return chart;
    }

    [[nodiscard]] const Raster& raster() const { return tile ? tile->raster : chart->rasterPage->raster; }
    [[nodiscard]] Bounds bounds() const { return retainedBounds.value_or(tile ? tile->bounds : raster().bounds); }
};

struct ChartRasterSelection {
    struct Sheet {
        std::vector<ChartRasterDraw> requested;
        std::vector<ChartRasterDraw> filtered;
        std::vector<ChartRasterDraw> retained;
    };
    std::vector<Sheet> sheets;
    // Oldest at the back, so pressure can reclaim one at a time.
    std::vector<RasterTextureKey> inactive;
};

// A short index into the existing tile and texture caches. Neither CPU
// bitmaps nor GPU resources are kept alive by the index.
struct RecentRasterPage {
    DatasetVersionRef version;
    std::string id;
    ChartMeshPage page;
    double requestedScale;
    std::vector<std::weak_ptr<const ChartRasterTile>> tiles;
    bool filtered;
};

struct PresentedChartRaster {
    std::shared_ptr<const Chart> chart;
    // A zoom reversal may present tiles borrowed from a previous page.
    std::shared_ptr<const ChartRasterTile> tile;
    Bounds bounds;
};

struct PresentedView {
    View camera;
    Point logical;
    Point framebuffer;
    double windowScale{1};
    bool relief{};
    std::optional<Bounds> raster;
    std::shared_ptr<const PickAlpha> rasterAlpha;
    std::vector<PresentedChartRaster> chartRasters;
    std::shared_ptr<const PickAlpha> atlasAlpha;
    std::vector<std::shared_ptr<const Chart>> charts;
    std::vector<VisibleTile> tiles;
    std::size_t reliefAreaCount{};
    double symbolScale{1};
    std::vector<OverlayId> limitedOverlays;
    std::vector<OverlayId> limitedUi;
};

struct ScreenAnnotation {
    std::size_t chartIndex;
    double shift;
    std::uint64_t order;
    std::uint64_t stable;
    Point anchor;
    Bounds pixels;
    float rank;
    LayoutKind kind;
    bool movable;
    VisibilityMetadata visibility;
    int priority{};
    std::optional<Point> position;
    std::size_t association{};
    bool obsolete{};
    std::size_t firstDraw{noAnnotation};
    const VisibilityController* controller{};
    bool hazardDepth{};
    bool compactable{};
    SymbolAtlas::PointDetail detail{};
    float glyphScale{1};
    float fullScale{1}; // The size before a crowded place makes it smaller.
    bool moored{}; // A floating buoy over the seabed.
    bool carriesAid{}; // A structure with a light or other aid attached.
    bool carriesHazard{}; // Its rank is the most dangerous one attached.
    bool standsIn{}; // Shown over a finer chart whose own copy is past its scale limit.
    bool figure{}; // The ring, sector arcs or short sector legs around a light.
};

struct AnnotationDraw {
    VisibleTile draw;
    std::size_t annotation{noAnnotation};
    std::size_t sequence{};
    std::size_t paintBefore{noAnnotation};
    std::size_t next{noAnnotation};
};

// A buoy shown over the seabed. Its chain hangs from the placed symbol.
struct ReliefMooring {
    Point anchor; // Projected, in the world copy of its draw.
    Point offset; // Symbol placement, in logical pixels with y up.
    std::size_t draw{}; // One of its symbol draws in visible_.
};

// Push constants of one chain. Ends are framebuffer pixels from the top
// left. Depths use the terrain's normalized device depth.
struct MooringChain {
    std::array<float, 4> ends;
    std::array<float, 2> depths;
    std::array<float, 2> viewport;
    std::array<float, 4> color;
    float width;
    float pitch;
    float stroke;
    float padding{};
};

// Push constants shared with night.vert and night.frag. Mercator positions
// are in radians, with eastings measured from the sun.
struct NightShadow {
    std::array<float, 2> center;
    std::array<float, 2> right;
    std::array<float, 2> down;
    float declination;
    float opacity;
};

struct Upload {
    Page* page{};
    const TileVertices* vertices{};
    VkBufferCopy copy{};
};

// Each layer owns its ID space, meshes, textures and admission results.
// Only the frame fence and render pass are shared between layers.
struct OverlayLayer {
    explicit OverlayLayer(const std::shared_ptr<ResourceManager>& resources) : scene(resources) {}
    OverlayScene scene;
    std::unordered_map<const OverlayImage*, std::unique_ptr<Texture>> textures;
    std::vector<OverlayId> limited;
    std::uint64_t generation{};
};

struct OverlayFrame {
    Buffer vertices;
    std::unordered_map<std::uint32_t, std::uint64_t> meshRevisions;
    std::unordered_map<OverlayId, std::uint32_t> packedOffsets;
    bool packed{};
    bool complete{};
    std::uint64_t generation{};
};

// Coordinate lines and the scale frame. One mesh and one glyph image keep the
// whole layer in a single draw.
struct GraticuleLayer {
    GraticuleScene scene;
    std::unique_ptr<Texture> texture;
    std::vector<Bounds> obstacles;
};

struct GraticuleFrame {
    Buffer vertices;
    std::uint32_t count{};
    std::uint64_t generation{};
};

struct RadarBuffer {
    Buffer data;
    VkDescriptorSet set{};
    std::string id;
    std::uint64_t generation{};
    std::vector<std::uint64_t> sequences;
    Point anchor{};
    unsigned stride{}, segments{}, instances{};
};
struct RadarTransform {
    float x, y, rightX, rightY, downX, downY;
    unsigned stride, segments, slices;
};
struct Frame {
    std::array<RadarBuffer, chart_api::chart::Radar::maxSources> radar;
    VkCommandBuffer commands{};
    VkSemaphore imageAvailable{};
    VkFence ready{};
    Buffer staging;
    // Each mapped buffer is written only after its frame fence has completed.
    OverlayFrame overlays;
    OverlayFrame ui;
    GraticuleFrame graticule;
    std::uint64_t serial{};
    std::vector<TerrainTileId> profiledTerrainUploads;
    terrain_trace::TimePoint terrainSubmitted{};
    std::uint64_t profiledTerrainFrame{};
    bool gpuTimePending{};
};

struct SwapImage {
    VkImage image{};
    VkImageView view{};
    VkFramebuffer framebuffer{};
    VkSemaphore presentReady{};
};

struct AttachmentImage {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkDeviceSize bytes{};
    ResourceReservation reservation;
};

using Clock = std::chrono::steady_clock;
inline double millis(Clock::duration duration) { return std::chrono::duration<double, std::milli>(duration).count(); }

struct Profile {
    std::size_t frames{}, draws{}, gpuFrames{}, reliefUploads{}, terrainTriangles{};
    std::size_t stalls{};
    double cpu{}, wait{}, tiles{}, record{}, present{}, gpu{}, slowest{}, slowestGpu{}, reliefUpload{};
    VkDeviceSize geometry{}, basemapGeometry{}, staging{}, multisample{}, reliefUploadBytes{};
    VkDeviceSize vectorUploadBytes{};
    double annotationLayout{}, rasterPrepare{}, rasterPrepareMax{};
    std::vector<double> frameTimes{};
    std::vector<double> gpuTimes{};
};

// A render pass and its pipelines for one attachment configuration.
struct ChartPipelines {
    std::array<VkPipeline, 4> formats{};
    explicit operator bool() const { return formats.front(); }
    VkPipeline operator[](VertexFormat format) const { return formats[static_cast<unsigned>(format)]; }
};

struct PipelineSet {
    VkFormat format{VK_FORMAT_UNDEFINED};
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    VkFormat depth{VK_FORMAT_UNDEFINED};
    VkRenderPass renderPass{};
    ChartPipelines chart{};
    VkPipeline raster{};
    ChartPipelines reliefFill{}, reliefChartFill{};
    VkPipeline terrain{}, terrainShade{};
    VkPipeline mooringChain{};
    VkPipeline night{}, radar{};
};

struct ChartTransform {
    std::array<float, 2> tileCenter;
    std::array<float, 2> worldToClip;
    std::array<float, 2> pixelToClip;
    std::array<float, 2> cameraRight;
    std::array<float, 2> cameraUp;
    float pixelsPerMeter;
    std::uint32_t oriented;
    std::uint32_t flags;
    std::uint32_t reliefFill;
    std::array<float, 2> layoutOffset;
    float glyphScale{1};
    std::uint32_t uniformColor{};
    // Tile offset in metres and the world lattice phase at the view centre.
    std::array<float, 2> waterOffset{};
    std::array<float, 2> waterPhase{};
    // Camera-relative page rectangle. Zero scale disables clipping.
    std::array<float, 2> pageCenter{};
    std::array<float, 2> pageScale{};
};

struct RasterTransform {
    std::array<std::array<float, 2>, 4> corners;
    std::array<float, 2> textureStart;
    std::array<float, 2> textureEnd;
    std::uint32_t filtered;
};

struct TerrainTransform {
    std::array<float, 2> origin;
    std::array<float, 2> right;
    std::array<std::int32_t, 2> startupOffset{};
    std::array<float, 2> worldToClip;
    float step{};
    float cosine;
    float sine;
    float depthScale;
    float centerNorthing;
    float heightLimit;
    float landExaggeration;
    float depthExaggeration;
    std::array<float, 3> sunDirection;
    float shading;
    float opacity;
    float paletteLight;
    std::uint32_t flags;
    std::uint32_t edgeModes{};
    std::array<float, 2> lodEyeOffset{};
    float lodEyeHeight{};
    float inverseLodEnd{};
    std::uint32_t patchAdmission{};
    std::uint32_t edgeAdmissions{};
    std::array<std::int32_t, 2> latticeOrigin{};
};

inline constexpr auto terrainRefinementDuration = std::chrono::milliseconds(40);
inline constexpr auto terrainSourceTransitionDuration = std::chrono::milliseconds(100);
inline constexpr auto terrainStartupStagingDuration = std::chrono::milliseconds(48);

struct TerrainPreviousSurface {
    std::shared_ptr<const HeightTile> source;
    std::unique_ptr<Texture> texture;
};

struct TerrainGeometry {
    std::weak_ptr<const HeightTile> source;
    std::unique_ptr<Texture> texture;
    std::optional<Clock::time_point> exposed{};
    std::optional<TerrainPreviousSurface> previous{};
    std::uint64_t lastDraw{};
    bool admissionReported{};
};

struct TerrainDraw {
    TerrainTileId id;
    TerrainGeometry* geometry;
    TerrainGeometry* parent;
    int quadrant;
    std::array<std::size_t, 4> edgeGroups{};
    std::array<std::size_t, 4> cornerGroups{};
    std::array<int, 4> cornerLocks{-1, -1, -1, -1};
    std::uint32_t edgeModes{};
    std::uint32_t edgeAdmissions{};
    std::uint32_t cornerAdmissions{};
    std::uint32_t pinnedCorners{};
    float admissionMorph{};
    std::uint32_t replacementPhase{65535};
    bool startupBlend{};
    bool parentGrid{};
    bool shoreGrid{};
    double shift{};
    bool sourceContributes{};
    bool sourceAdmitted{};
    bool outsideClip{};
};

struct PresentedTerrainTile {
    TerrainTileId id;
    std::weak_ptr<const HeightTile> admitted;
    std::weak_ptr<const HeightTile> entering;
};

struct OverlayTerrainPatch {
    std::shared_ptr<const HeightTile> tile;
    std::shared_ptr<const HeightTile> parent;
    std::shared_ptr<const HeightTile> previousTile;
    std::shared_ptr<const HeightTile> previousParent;
    std::shared_ptr<const HeightTile> startupRoot;
    int quadrant;
    std::uint32_t edgeModes, edgeAdmissions, cornerAdmissions, pinnedCorners, replacementPhase;
    float admissionMorph;
    double shift;

    bool operator==(const OverlayTerrainPatch&) const = default;
};

inline constexpr int wholeTerrainTile = 4;
inline constexpr std::uint32_t terrainIndicesPerQuadrant = HeightTile::intervals * HeightTile::intervals * 6 / 4;
inline constexpr std::uint32_t parentIndicesPerQuadrant = terrainIndicesPerQuadrant / 4;
inline constexpr std::uint32_t shoreIndicesPerQuadrant = terrainIndicesPerQuadrant * 4;
static_assert(HeightTile::intervals % 4 == 0);
enum class TerrainEdge : std::uint32_t { natural, collapse, pin };
enum class TerrainReclaim { inactive, detail, fallback };
enum class TerrainStartup { awaitingRoot, staging, blending, complete };
enum class ChartGeometryLimit { none, other, coverage };

inline std::array<std::int32_t, 4> terrainGridBounds(int quadrant) {
    const auto intervals = HeightTile::intervals;
    if (quadrant == wholeTerrainTile) return {0, 0, intervals, intervals};
    const auto half = intervals / 2;
    const auto west = (quadrant % 2) * half;
    const auto north = (quadrant / 2) * half;
    return {west, north, west + half, north + half};
}

inline TerrainTileId terrainParent(TerrainTileId id) {
    return {id.zoom - 1, id.x / 2, id.y / 2};
}

inline std::uint32_t terrainIndexCount(const TerrainDraw& draw) {
    const auto quadrant = draw.shoreGrid ? shoreIndicesPerQuadrant :
        draw.parentGrid ? parentIndicesPerQuadrant : terrainIndicesPerQuadrant;
    return (draw.quadrant == wholeTerrainTile ? 4 : 1) * quadrant;
}

[[nodiscard]] inline bool shadesChart(View view) {
    return view.relief.mode == ReliefPresentation::shaded;
}

enum class DrawPass { chart, raster, reliefFill, reliefChartFill, terrain, terrainShade, mooringChain, night, radar };

static_assert(sizeof(ChartTransform) == 104);
static_assert(sizeof(MooringChain) == 64);
static_assert(sizeof(NightShadow) == 32);
static_assert(sizeof(RasterTransform) == 52);
static_assert(sizeof(TerrainTransform) == 128);
static_assert(offsetof(TerrainTransform, sunDirection) == 64);
static_assert(offsetof(TerrainTransform, lodEyeOffset) == 96);
static_assert(offsetof(TerrainTransform, patchAdmission) == 112);
static_assert(offsetof(TerrainTransform, latticeOrigin) == 120);
// Keep the CDLOD constants shared with terrain.vert in sync.
static_assert(worldWidth == 40075016.68557849 && terrainLodMorphStart == 0.75);
inline double dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}


} // namespace render_detail

using namespace render_detail;

class Renderer::Impl {
public:
    Impl(SDL_Window* window, RendererOptions options)
        : window_(window), options_(options), overlays_(options.resources), ui_(options.resources) {}
    ~Impl();

    bool chartText_{true}, lightFigures_{true};
    void setAnnotationLayers(bool text, bool lights) {
        if (chartText_ == text && lightFigures_ == lights) return;
        chartText_ = text;
        lightFigures_ = lights;
        selectedView_.reset();
    }
    chart_api::chart::vulkan::Composition composition_{};
    std::optional<chart_api::chart::Viewport> viewport_;
    VkRect2D chartArea_{};
    VkViewport chartViewport(float minimum, float maximum) const {
        return {float(chartArea_.offset.x), float(chartArea_.offset.y), float(chartArea_.extent.width),
                float(chartArea_.extent.height), minimum, maximum};
    }
    void initialize();
    void addChart(const Chart& chart);
    void addChart(std::shared_ptr<const Chart> chart);
    void removeChart(const Chart& chart);
    void setActiveCharts(std::span<const Chart* const> charts);
    void setBasemap(const BasemapRenderSet& basemap);
    void setBasemapPalette(ChartPalette palette);
    void setSymbolScale(double scale);
    void setChartDisplay(ChartDisplay display) {
        if (display_ == display) return;
        if (display_.visibility != display.visibility) recentlyVisible_.clear();
        display_ = display;
        selectedView_.reset();
        basemapSelectedView_.reset();
        overlayView_.reset();
    }
    void setTerrainTiles(std::vector<std::shared_ptr<const HeightTile>> tiles, std::optional<bool> hierarchyPending);
    bool setAtlas(const SymbolAtlas& atlas);
    void resetAtlas() { symbolAtlasLoaded_ = false; }
    // Until a chart brings its symbols.
    void setBlankAtlas(ChartPalette palette);
    void showOriginalRaster(bool original) { originalRaster_ = original; }
    void setRaster(const Raster& raster);
    void clearRaster();
    OverlayBatchResult applyOverlayBatch(OverlayBatch batch);
    OverlayBatchResult applyUiBatch(OverlayBatch batch);
    void setGraticule(std::optional<GraticuleStyle> style) { graticule_.scene.setStyle(style); }
    void setNightShadow(std::optional<GeoPoint> sun) { sun_ = sun; }
    [[nodiscard]] std::span<const OverlayId> unavailableUi() const { return presentedView_.limitedUi; }
    [[nodiscard]] std::vector<OverlayHit> pickOverlays(Point point, double tolerance) const {
        auto hits = overlays_.scene.pickPresented(point, tolerance);
        const auto& limited = presentedView_.limitedOverlays;
        if (!limited.empty()) {
            std::erase_if(hits, [&](const OverlayHit& hit) {
                return std::ranges::find(limited, hit.id) != limited.end();
            });
        }
        return hits;
    }
    [[nodiscard]] GeometryActivity geometryActivity() const { return geometryActivity_; }
    [[nodiscard]] std::span<const OverlayId> unavailableOverlays() const {
        return presentedView_.limitedOverlays;
    }
    [[nodiscard]] PresentedPick pick(Point pixel, double logicalTolerance, PixelSpace space) const;
    void inspectVisibility(Point pixel) {
        visibilityProbe_ = pixel;
        selectedView_.reset();
    }
    [[nodiscard]] VisibilityReport visibilityReport() const { return visibilityReport_; }
    [[nodiscard]] RenderResourceCounts resourceCounts() const;
    [[nodiscard]] bool presentedTerrainTile(TerrainTileId id, const HeightTile* source, bool includeTransition) const;
    [[nodiscard]] std::span<const VisibilityFinding> visibilityFindings() const { return visibilityFindings_; }
    [[nodiscard]] bool reliefUploadMayRetry();
    [[nodiscard]] bool terrainHierarchyMayAdvance() const;
    [[nodiscard]] bool prepareDrawable();
    [[nodiscard]] bool chartGeometryUploadPending() const {
        return blockedChartGeometryTerrain_.has_value() || blockedChartGeometryHeadroom_.has_value();
    }
    [[nodiscard]] bool chartGeometryUploadMayRetry();
    [[nodiscard]] bool chartRasterUploadMayRetry();
    [[nodiscard]] bool basemapUploadMayRetry();
    [[nodiscard]] bool basemapViewReady() const { return basemapViewReady_; }
    [[nodiscard]] std::span<const Chart* const> supersededBasemapPages() const { return supersededBasemapPages_; }
    [[nodiscard]] std::span<const Chart* const> presentedBasemapPages() const { return presentedBasemapPages_; }
    void requestSnapshot() {
        snapshot_.reset();
        snapshotRequested_ = true;
    }
    [[nodiscard]] std::optional<Raster> takeSnapshot() { return std::exchange(snapshot_, std::nullopt); }
    bool draw(View view, std::span<chart_api::chart::detail::RadarImage> radar);
    void resize() { swapchainDirty_ = true; }
    [[nodiscard]] std::string deviceName() const { return deviceProperties_.deviceName; }

private:
    [[nodiscard]] bool showsWorldOverview(View view, int width, int height) const {
        return (!display_.inspecting() || !display_.showsNautical()) && usesWorldOverview(
            view, {static_cast<double>(width), static_cast<double>(height)});
    }
    [[nodiscard]] bool showsRelief(View view, int width, int height) const {
        return display_.shows(ChartLayer::relief) && usesRelief(view) &&
            (!showsWorldOverview(view, width, height) || !wantedTerrain_.empty());
    }
    void createInstance();
    void selectDevice();
    void createDevice();
    void createFrames();
    void createTextureResources();
    [[nodiscard]] VkSampleCountFlagBits sampleCount(VkFormat format, VkExtent2D extent) const;
    [[nodiscard]] VkFormat depthFormat(VkSampleCountFlagBits samples, VkExtent2D extent) const;
    void createPipeline(VkFormat format);
    void destroyPipelines(PipelineSet& set) const;
    void createDrawPipeline(VkFormat format, DrawPass pass, ChartPipelines& output) const;
    void createDrawPipeline(VkFormat format, DrawPass pass, VkPipeline& output,
                            VertexFormat vertices = VertexFormat::general) const;
    bool createAttachment(AttachmentImage& attachment, VkFormat format, VkImageUsageFlags usage,
                          VkImageAspectFlags aspect);
    void destroyAttachment(AttachmentImage& attachment);
    void destroyImages();
    bool recreateSwapchain(int width, int height);
    void createImages();
    void createFramebuffers();
    void destroyFramebuffers();
    void chooseAttachments();
#if CHART_API_RECYCLE_GPU_MEMORY
    [[nodiscard]] IdleGpuMemory::Block allocateMemory(const VkMemoryAllocateInfo& info, bool mapped,
                                                      const char* operation) const;
#endif
    void createBuffer(Buffer& buffer, VkDeviceSize capacity, BufferPurpose purpose,
                      Priority priority = currentJobPriority()) const;
    [[nodiscard]] std::unique_ptr<Texture> createWritableTexture(VkExtent2D extent, const SymbolAtlas* symbols,
                                                                 Priority priority,
                                                                 std::shared_ptr<TextureDescriptorPool> sharedPool = {},
                                                                 std::optional<TerrainTileId> terrainId = {}) const;
    [[nodiscard]] std::unique_ptr<Texture> createTexture(VkExtent2D extent, std::span<const std::uint8_t> rgba,
                                                        const SymbolAtlas* symbols = nullptr,
                                                        Priority priority = currentJobPriority()) const;
    // White pixels with the opacity of the atlas.
    [[nodiscard]] std::unique_ptr<Texture> createWhiteTexture(VkExtent2D extent, const SymbolAtlas& atlas) const;
    [[nodiscard]] std::optional<std::uint32_t> memoryType(std::uint32_t allowed,
                                                          VkMemoryPropertyFlags flags) const;
    void selectTiles(View view, int width, int height);
    void selectChartAnnotations(const ViewFootprint& footprint, ViewBasis basis, Bounds screen, bool relief,
                                bool world, bool showLabels);
    enum class HigherCoverage : std::uint8_t { none, covered, aidPastScale };
    // How the charts above this one treat a mark. Past their producer's scale
    // limit for a major aid, they leave the place of that aid to this chart.
    [[nodiscard]] HigherCoverage higherCoverage(std::size_t chartIndex, Point anchor, const VisibilityMetadata& feature,
                                                View view) const;
    // Shrink the rings and sectors of lights that crowd each other on wide views.
    void sizeLightFigures(const ViewFootprint& footprint, Bounds screen);
    [[nodiscard]] bool aidPastScale(const ChartTiles& chart, Point anchor, View view) const;
    void inspectAnnotation(const Chart& chart, LayoutKind kind, Bounds bounds, VisibilityCause cause,
                           double scaleLimit = 0);
    void prepareGeometry(Frame& frame, std::vector<RasterTextureKey>& inactiveRasters);
    void selectBasemap(View view, int width, int height);
    void prepareBasemap(Frame& frame, View view, int width, int height);
    void projectOverlays(View view, int width, int height, Point drawable);
    bool updateOverlayTerrain(View view);
    [[nodiscard]] std::vector<OverlayTerrainPatch> terrainSurfacePatches() const;
    void prepareMooringChains(View view, int width, int height);
    void retireUnusedOverlayTextures(OverlayLayer& layer);
    void projectUi(Point logical, Point drawable);
    void prepareGraticule(Frame& frame, View view, Point logical, Point drawable);
    bool reclaimGraticule();
    [[nodiscard]] std::size_t recordGraticule(VkCommandBuffer commands, const GraticuleFrame& frame,
                                              int width, int height) const;
    void prepareOverlays(OverlayLayer& layer, OverlayFrame& frame);
    void uploadOverlayImages(VkCommandBuffer commands, const OverlayLayer& layer, const OverlayFrame& frame);
    ResidentTile uploadTile(const Tile& tile, Frame& frame, bool basemap = false);
    Page* recyclePage(VkDeviceSize size, bool atLimit, bool basemap);
    bool reclaimBasemapGeometry();
    [[nodiscard]] std::optional<std::uint64_t> pendingTerrainFence() const;
    void forgetTile(const Tile& tile);
    void freePage(const Page& page);
    [[nodiscard]] VkDeviceSize basemapBufferLimit() const;
    void releaseEmptyPages();
    bool releaseUnusedPages(bool reclaimOne = false);
    void recordUploads(Frame& frame);
    void releaseCompletedTextures();
    bool pollCompletedFrames(const char* operation = "Vulkan relief retirement frame status");
    [[nodiscard]] std::size_t gpuUploadHeadroom() const;
    bool waitForSubmittedFrame(std::uint64_t lastUse);
    bool waitForRetiredTextures();
    void uploadTexture(VkCommandBuffer commands, Texture& texture,
                       VkPipelineStageFlags sampling = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) const;
    void uploadRaster(VkCommandBuffer commands);
    ChartRasterSelection selectChartRasters(View view, int width, int height);
    RasterTextureCache::iterator retireChartRasterTexture(RasterTextureCache::iterator item);
    bool reclaimRasterTextureBudget(std::vector<RasterTextureKey>& inactive);
    void rememberRasterPage(const Chart& chart);
    void prepareChartRasters(ChartRasterSelection& selection);
    void uploadChartRasters(VkCommandBuffer commands);
    std::size_t prepareTerrain(View view, int width, int height);
    void buildTerrainCoverage(View view, int height, Bounds viewport, Clock::time_point now);
    void advanceTerrainStartup(Clock::time_point now, Bounds viewport, bool canAdmitLateHierarchy);
    void finishTerrainStartup(Clock::time_point now);
    bool reclaimTerrain(TerrainReclaim scope = TerrainReclaim::inactive);
    void retireTerrainTexture(std::unique_ptr<Texture> texture);
    [[nodiscard]] std::unique_ptr<Texture> createTerrainTexture(const HeightTile& tile);
    [[nodiscard]] std::vector<TerrainTileId> terrainReplacementBatch(std::size_t uploadLimit) const;
    std::size_t recordTerrain(VkCommandBuffer commands, View view, ViewBasis basis, int width, int height) const;
    std::size_t recordRelief(VkCommandBuffer commands, View view, ViewBasis basis, int width, int height,
                             std::span<const VisibleTile> coastline, std::span<const VisibleTile> fills) const;
    std::size_t recordMooringChains(VkCommandBuffer commands) const;
    std::size_t recordNightShadow(VkCommandBuffer commands, View view, int width, int height) const;
    std::size_t recordRaster(VkCommandBuffer commands, const Texture& texture, Bounds bounds, View view, ViewBasis basis,
                             int width, int height, bool filtered = false) const;
    std::size_t recordNative(VkCommandBuffer commands, View view, ViewBasis basis, int width, int height,
                             std::span<const VisibleTile> draws, bool uprightOffsets = false,
                             bool reliefFill = false, const Texture* palette = nullptr,
                             bool protectDepth = false) const;
    std::size_t recordBackground(VkCommandBuffer commands, View view, ViewBasis basis, int width, int height,
                                  std::span<const VisibleTile> coastline, bool reliefFill) const;
    std::size_t recordOverlays(VkCommandBuffer commands, const OverlayLayer& layer, const OverlayFrame& frame,
                               int width, int height, int weatherPass = 0) const;
    std::size_t recordChart(const Frame& frame, std::uint32_t image, View view,
                            int width, int height);
    void readGpuTime(std::size_t frame);
    void printProfile(double idleTime);
    void recordPresentation(VkCommandBuffer commands, VkImage image, bool capture) const;
    void completeSnapshot(const Frame& frame, View view, int width, int height);

    SDL_Window* window_;
    RendererOptions options_;
    ChartDisplay display_;
    float symbolScale_{1};
    bool originalRaster_{};
    Profile profile_;
    VkQueryPool timestamps_{};
    std::uint32_t timestampBits_{};
    // Registered charts, and the ones the active plan draws in paint order.
    std::unordered_map<const Chart*, ChartTiles> charts_;
    std::unordered_map<const Chart*, std::shared_ptr<const Chart>> chartOwners_;
    std::vector<const ChartTiles*> active_;
    const ChartTiles coastline_{chartTiles(worldCoastline())};
    BasemapRenderSet basemap_;
    ChartPalette requestedBasemapPalette_{ChartPalette::day};
    std::optional<ChartPalette> basemapPalette_;
    std::unique_ptr<Texture> basemapTexture_;
    std::optional<View> basemapSelectedView_;
    int basemapSelectedWidth_{}, basemapSelectedHeight_{};
    std::vector<VisibleTile> basemapVisible_, basemapDraws_;
    std::vector<BasemapDrawGroup> basemapGroups_;
    std::vector<const Chart*> supersededBasemapPages_;
    std::vector<const Chart*> presentedBasemapPages_;
    std::optional<BlockedBasemapUpload> blockedBasemapUpload_;
    bool basemapReadyToPresent_{};
    bool basemapViewReady_{};
    VkInstance instance_{};
    VkSurfaceKHR surface_{};
    VkPhysicalDevice physical_{};
    VkPhysicalDeviceProperties deviceProperties_{};
    VkPhysicalDeviceMemoryProperties memoryProperties_{};
    QueueFamilies queues_{};
    VkDevice device_{};
#if CHART_API_RECYCLE_GPU_MEMORY
    mutable IdleGpuMemory idleMemory_;
#endif
    VkQueue graphicsQueue_{};
    VkQueue presentQueue_{};
    VkCommandPool commandPool_{};
    std::array<Frame, framesInFlight> frames_;
    std::size_t frameIndex_{};
    VkSwapchainKHR swapchain_{};
    VkExtent2D extent_{};
    VkFormat format_{VK_FORMAT_UNDEFINED};
    VkSampleCountFlagBits samples_{VK_SAMPLE_COUNT_1_BIT};
    bool snapshotSupported_{};
    bool snapshotRequested_{};
    Buffer snapshotBuffer_;
    std::optional<Raster> snapshot_;
    VkPipelineLayout pipelineLayout_{};
    VkRenderPass renderPass_{};
    ChartPipelines pipeline_{};
    VkSampler textureSampler_{};
    VkDescriptorSetLayout textureDescriptors_{};
    VkDescriptorSetLayout symbolDescriptors_{};
    VkPipelineLayout rasterLayout_{};
    VkPipeline rasterPipeline_{};
    ChartPipelines reliefFillPipeline_{};
    ChartPipelines reliefChartFillPipeline_{};
    VkPipelineLayout terrainLayout_{};
    VkPipeline terrainPipeline_{};
    VkPipeline terrainShadePipeline_{};
    VkPipelineLayout mooringChainLayout_{};
    VkPipeline mooringChainPipeline_{};
    VkPipelineLayout nightLayout_{};
    VkPipeline nightPipeline_{};
    VkPipeline radarPipeline_{};
    VkPipelineLayout radarLayout_{};
    VkDescriptorSetLayout radarDescriptors_{};
    VkDescriptorPool radarPool_{};
    void initRadar();
    void prepareRadar(Frame&, std::span<chart_api::chart::detail::RadarImage>);
    unsigned recordRadar(const Frame&, View, int, int) const;
    std::shared_ptr<TextureDescriptorPool> terrainDescriptors_;
    Buffer terrainIndices_;
    std::uint64_t terrainIndicesLastUse_{};
    std::map<TerrainTileId, std::shared_ptr<const HeightTile>> wantedTerrain_;
    std::map<TerrainTileId, TerrainGeometry> terrain_;
    std::vector<TerrainDraw> terrainCoverage_;
    std::size_t terrainCornerGroupCount_{};
    std::vector<TerrainDraw> visibleTerrain_;
    std::optional<std::tuple<View, int, int>> settledTerrainView_;
    std::vector<PresentedTerrainTile> presentedTerrainTiles_;
    // GPU cache entries can outlive their CPU source. Pin only the surfaces
    // used by the last presented frame so a replacement can retain both.
    std::vector<std::shared_ptr<const HeightTile>> presentedTerrainSources_;
    bool presentedTerrainRootOnly_{};
    std::uint64_t lastTerrainDraw_{};
    std::optional<Clock::time_point> terrainReplacementStart_;
    std::uint32_t terrainReplacementPhase_{};
    std::uint32_t terrainReplacementPresentedPhase_{};
    TerrainStartup terrainStartup_{TerrainStartup::awaitingRoot};
    std::optional<Clock::time_point> terrainStartupTime_;
    std::map<TerrainTileId, std::shared_ptr<const HeightTile>> terrainStartupTiles_;
    std::set<TerrainTileId> terrainStartupPresented_;
    std::uint32_t terrainStartupPhase_{};
    std::uint32_t terrainStartupPresentedPhase_{};
    std::optional<bool> terrainHierarchyPending_;
    Bounds terrainCoverageViewport_;
    bool terrainCoverageDirty_{true};
    bool terrainTransitionPending_{};
    std::optional<Clock::time_point> nextTerrainAdmission_;
    bool terrainUploadPending_{};
    double terrainDepthHalfSpan_{1};
    VkFormat depthFormat_{VK_FORMAT_UNDEFINED};
    std::optional<std::size_t> blockedReliefHeadroom_;
    std::optional<std::uint64_t> blockedReliefOffscreen_;
    std::unique_ptr<Texture> symbolTexture_;
    bool symbolAtlasLoaded_{};
    std::uint32_t background_{};
    std::unique_ptr<Texture> pendingRaster_;
    std::unique_ptr<Texture> activeRaster_;
    RasterTextureCache chartRasterTextures_;
    std::vector<RecentRasterPage> recentRasterPages_;
    std::vector<ChartRasterDraw> chartRasterDraws_;
    std::optional<std::size_t> blockedChartRasterHeadroom_;
    std::optional<std::size_t> blockedChartGeometryHeadroom_;
    std::optional<std::uint64_t> blockedChartGeometryTerrain_;
    std::optional<std::uint64_t> blockedChartRasterTerrain_;
    ChartGeometryLimit chartGeometryLimit_{};
    std::vector<std::unique_ptr<Texture>> retiredTextures_;
    std::vector<SwapImage> images_;
    AttachmentImage multisampleColor_;
    AttachmentImage depth_;
    bool swapchainDirty_{true};
    bool mailboxReported_{};
    // Attachment configuration of the active pipelines, and inactive sets kept for reuse.
    VkFormat pipelineFormat_{VK_FORMAT_UNDEFINED};
    VkSampleCountFlagBits pipelineSamples_{VK_SAMPLE_COUNT_1_BIT};
    VkFormat pipelineDepth_{VK_FORMAT_UNDEFINED};
    std::vector<PipelineSet> pipelineSets_;
    std::vector<VisibleTile> visible_;
    ScreenLayout screenLayout_;
    SoundingGrid soundingGrid_;
    std::vector<ScreenAnnotation> screenAnnotations_;
    std::vector<AnnotationDraw> annotationDraws_;
    std::vector<std::size_t> freeAnnotationDraws_;
    std::vector<VisibleTile> annotationPaint_;
    std::vector<std::size_t> annotationOrder_;
    std::unordered_set<std::uint64_t> recentlyVisible_, visibleHistory_;
    std::vector<Bounds> chartLayoutObstacles_;
    std::vector<Bounds> overlayObstacles_;
    OverlayLayer overlays_;
    OverlayLayer ui_;
    GraticuleLayer graticule_;
    std::optional<GeoPoint> sun_;
    Point uiSize_, uiDrawable_;
    bool uiDirty_{};
    std::vector<OverlayTerrainPatch> overlayTerrain_;
    std::vector<ReliefMooring> reliefMoorings_;
    std::vector<MooringChain> mooringChains_;
    std::optional<View> overlayView_;
    Point overlaySize_;
    Point overlayDrawable_;
    std::uint64_t overlayTerrainRevision_{};
    GeometryActivity geometryActivity_;
    VisibilityReport visibilityReport_;
    std::optional<Point> visibilityProbe_;
    std::vector<VisibilityFinding> visibilityFindings_;
    std::size_t coastlineTileCount_{};
    std::size_t reliefAreaCount_{};
    std::optional<View> selectedView_;
    PresentedView presentedView_;
    bool hasPresentedView_{};
    bool presentedGeometryDirty_{true};
    int selectedWidth_{}, selectedHeight_{};
    std::vector<std::unique_ptr<Page>> pages_;
    std::unordered_map<const Tile*, ResidentTile> resident_;
    std::vector<Upload> uploads_;
    VkDeviceSize cachedBytes_{};
    VkDeviceSize cachedBasemapBytes_{};
    VkDeviceSize uploadBytes_{};
    std::uint64_t serial_{};
    std::uint64_t completedSerial_{};
};

} // namespace chart
