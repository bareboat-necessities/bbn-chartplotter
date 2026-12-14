/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer.hpp"
#include "render/overlay_scene.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/world_coastline.hpp"
#include "core/coordinates.hpp"
#include "core/navigation.hpp"
#include "portrayal/palette.hpp"
#include "terrain/height_tile.hpp"
#include "terrain/terrain_lod.hpp"
#include "terrain/terrain_trace.hpp"
#include "render/screen_layout.hpp"
#include "scheduler/resource_manager.hpp"

#include "chart_frag_spv.hpp"
#include "chart_vert_spv.hpp"
#include "raster_frag_spv.hpp"
#include "raster_vert_spv.hpp"
#include "terrain_frag_spv.hpp"
#include "terrain_vert_spv.hpp"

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

namespace chart {
namespace {

constexpr auto waitForever = std::numeric_limits<std::uint64_t>::max();
constexpr std::size_t framesInFlight = 2;
constexpr VkDeviceSize mebibyte = 1024U * 1024;
constexpr VkDeviceSize pageBytes = 2 * mebibyte;
constexpr VkDeviceSize basemapBufferBytes = 512 * 1024;
constexpr VkDeviceSize inactiveRasterTileBytes = 16 * mebibyte;
constexpr double reliefBuoyGroundLimit = 4.0;
constexpr std::size_t maxOptionalAnnotations = 65'536;
constexpr std::size_t noAnnotation = std::numeric_limits<std::size_t>::max();
constexpr VkFormat textureFormat = VK_FORMAT_R8G8B8A8_UNORM;

std::array<std::uint32_t, 4> basemapColors(ChartPalette palette) {
    // Muted colors separate unsurveyed basemap water from charted depth areas.
    switch (palette) {
    case ChartPalette::night:
        return {color(14, 24, 37), color(53, 42, 27), color(15, 27, 40), color(94, 75, 55)};
    case ChartPalette::dusk:
        return {color(62, 84, 105), color(115, 99, 75), color(63, 89, 113), color(132, 113, 90)};
    case ChartPalette::day:
        return {color(147, 181, 204), color(224, 210, 173), color(151, 189, 213), color(137, 120, 91)};
    }
    return {};
}

float reliefPaletteLight(ChartPalette palette) {
    switch (palette) {
    case ChartPalette::night: return 0.18F;
    case ChartPalette::dusk: return 0.45F;
    case ChartPalette::day: return 1.0F;
    }
    return 1.0F;
}

std::array<float, 3> reliefSunDirection(const ReliefStyle& style) {
    constexpr float radians = std::numbers::pi_v<float> / 180.0F;
    const float azimuth = style.lightAzimuth * radians;
    const float altitude = style.lightElevation * radians;
    const float horizontal = std::cos(altitude);
    return {std::sin(azimuth) * horizontal, std::cos(azimuth) * horizontal, std::sin(altitude)};
}

void check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " failed (VkResult " +
                                 std::to_string(result) + ")");
    }
}

[[noreturn]] void sdlError(const char* operation) {
    throw std::runtime_error(std::string(operation) + " failed: " + SDL_GetError());
}

template<class T>
T vkInfo(VkStructureType type) {
    T info{};
    info.sType = type;
    return info;
}

template<class T, class Query>
std::vector<T> enumerate(Query query, const char* operation) {
    for (;;) {
        std::uint32_t count{};
        check(query(&count, static_cast<T*>(nullptr)), operation);
        if (count == 0) {
            return {};
        }
        std::vector<T> values(count);
        const VkResult result = query(&count, values.data());
        if (result != VK_INCOMPLETE) {
            check(result, operation);
            values.resize(count);
            return values;
        }
    }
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

float clearChannel(unsigned value, VkFormat format) {
    const auto channel = static_cast<float>(value) / 255.0F;
    if (!srgbFormat(format)) {
        return channel;
    }
    return channel <= 0.04045F ? channel / 12.92F : std::pow((channel + 0.055F) / 1.055F, 2.4F);
}

struct QueueFamilies {
    std::uint32_t graphics;
    std::uint32_t present;
};

std::optional<QueueFamilies> findQueues(VkPhysicalDevice device, VkSurfaceKHR surface) {
    std::uint32_t count{};
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());
    std::optional<std::uint32_t> graphics;
    std::optional<std::uint32_t> present;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (families[index].queueCount == 0) {
            continue;
        }
        VkBool32 presents{};
        check(vkGetPhysicalDeviceSurfaceSupportKHR(device, index, surface, &presents),
              "Vulkan presentation support query");
        const bool renders = (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
        if (renders && presents) {
            return QueueFamilies{index, index};
        }
        if (renders && !graphics) {
            graphics = index;
        }
        if (presents && !present) {
            present = index;
        }
    }
    if (graphics && present) {
        return QueueFamilies{*graphics, *present};
    }
    return std::nullopt;
}

std::vector<VkSurfaceFormatKHR> surfaceFormats(VkPhysicalDevice device, VkSurfaceKHR surface) {
    return enumerate<VkSurfaceFormatKHR>([&](auto* count, VkSurfaceFormatKHR* formats) {
        return vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, count, formats);
    }, "Vulkan surface format query");
}

VkSurfaceFormatKHR selectFormat(std::span<const VkSurfaceFormatKHR> formats) {
    if (formats.empty()) {
        throw std::runtime_error("Vulkan surface has no presentation formats");
    }
    if (formats.size() == 1 && formats.front().format == VK_FORMAT_UNDEFINED) {
        return {VK_FORMAT_B8G8R8A8_UNORM, formats.front().colorSpace};
    }
    for (auto format : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        const auto match = std::ranges::find_if(formats, [format](auto candidate) {
            return candidate.format == format && candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        if (match != formats.end()) {
            return *match;
        }
    }
    return formats.front();
}

struct Buffer {
    VkDevice device{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    std::byte* mapped{};
    VkDeviceSize capacity{};
    ResourceReservation reservation;

    Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer() { reset(); }

    void reset() {
        if (!device) {
            return;
        }
        if (mapped) {
            vkUnmapMemory(device, memory);
        }
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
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
    }
};

enum class BufferPurpose { geometry, overlay, terrainIndex, upload, readback, uniform };

class GpuBudgetExceeded : public std::exception {
public:
    explicit GpuBudgetExceeded(const char* operation = "Vulkan managed memory budget exhausted") noexcept
        : operation_(operation) {}
    const char* what() const noexcept override { return operation_; }

private:
    const char* operation_;
};

bool gpuMemoryExhausted(VkResult result) {
    return result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY;
}

void checkGpuAllocation(VkResult result, const char* operation) {
    if (gpuMemoryExhausted(result)) throw GpuBudgetExceeded(operation);
    check(result, operation);
}

ResourceReservation reserveGpu(const RendererOptions& options, ResourceKind kind, VkDeviceSize bytes,
                               Priority priority = currentJobPriority()) {
    if (!options.resources) return {};
    if (bytes > std::numeric_limits<std::size_t>::max()) throw GpuBudgetExceeded{};
    auto reservation = options.resources->tryReserve(kind, static_cast<std::size_t>(bytes), priority);
    if (!reservation) throw GpuBudgetExceeded{};
    return std::move(*reservation);
}

// Match the atlas and raster samplers: linear filtering and a single clamped mip level.
template<class ReadAlpha>
double sampledAlpha(VkExtent2D extent, double u, double v, ReadAlpha readAlpha) {
    const auto position = [](double coordinate, std::uint32_t size) {
        return std::clamp(coordinate * size - 0.5, 0.0, static_cast<double>(size - 1));
    };
    const double x = position(u, extent.width), y = position(v, extent.height);
    const auto x0 = static_cast<std::size_t>(x), y0 = static_cast<std::size_t>(y);
    const auto x1 = std::min<std::size_t>(x0 + 1, extent.width - 1);
    const auto y1 = std::min<std::size_t>(y0 + 1, extent.height - 1);
    const auto row = [&](std::size_t i) {
        return std::lerp(readAlpha(i * extent.width + x0), readAlpha(i * extent.width + x1), x - x0);
    };
    return std::lerp(row(y0), row(y1), y - y0);
}

Point rasterCoordinates(Bounds bounds, Point point) {
    return {(point.x - bounds.west) / (bounds.east - bounds.west),
            (bounds.north - point.y) / (bounds.north - bounds.south)};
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

std::shared_ptr<const PickAlpha> makePickAlpha(VkExtent2D extent, std::span<const std::uint8_t> rgba,
                                               const RendererOptions& options, ResourceKind kind) {
    const auto pixels = rgba.size() / 4;
    if (!pixels) return {};
    auto alpha = std::make_shared<PickAlpha>();
    alpha->extent = extent;
    alpha->opaque = true;
    for (std::size_t i = 3; i < rgba.size(); i += 4) {
        if (rgba[i] != 255) {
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
        for (std::size_t i = 0; i < pixels; ++i) alpha->texels[i] = rgba[4 * i + 3];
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
    Bounds bounds;
    Buffer staging;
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
        vkFreeMemory(device, memory, nullptr);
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
    std::uint32_t firstVertex{};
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
        std::vector<ChartRasterDraw> retained;
    };
    std::vector<Sheet> sheets;
    // Oldest at the back, so pressure can reclaim one at a time.
    std::vector<RasterTextureKey> inactive;
};

struct PresentedChartRaster {
    std::shared_ptr<const Chart> chart;
    const ChartRasterTile* tile{}; // Owned by the presented chart's raster page.
    Bounds bounds;
};

std::optional<Bounds> rasterOverlap(Bounds first, Bounds second) {
    const auto shift = nearestWorldCopy(second.center(), first.center().x).x - second.center().x;
    const Bounds intersection{std::max(first.west, second.west + shift), std::max(first.south, second.south),
                              std::min(first.east, second.east + shift), std::min(first.north, second.north)};
    if (intersection.west < intersection.east && intersection.south < intersection.north) return intersection;
    return {};
}

struct PresentedView {
    View camera;
    Point logical;
    Point framebuffer;
    bool relief{};
    std::optional<Bounds> raster;
    std::shared_ptr<const PickAlpha> rasterAlpha;
    std::vector<PresentedChartRaster> chartRasters;
    std::optional<Bounds> chartRasterClip;
    std::shared_ptr<const PickAlpha> atlasAlpha;
    std::vector<std::shared_ptr<const Chart>> charts;
    std::vector<VisibleTile> tiles;
    std::size_t reliefAreaCount{};
    std::vector<OverlayId> limitedOverlays;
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
};

struct AnnotationDraw {
    VisibleTile draw;
    std::size_t annotation{noAnnotation};
    std::size_t sequence{};
    std::size_t paintBefore{noAnnotation};
    std::size_t next{noAnnotation};
};

// A source feature can have more than one portrayal location in a cell.
using AnchoredFeatureKey = std::tuple<std::size_t, double, std::uint64_t, double, double>;

AnchoredFeatureKey anchoredFeature(const ScreenAnnotation& entry, std::uint64_t feature) {
    return {entry.chartIndex, entry.shift, feature, entry.anchor.x, entry.anchor.y};
}

bool isPointSymbol(LayoutKind kind) {
    return kind == LayoutKind::aid || kind == LayoutKind::symbol;
}

std::uint64_t visibilityKey(const Chart& chart, std::uint64_t feature, LayoutKind kind) {
    const auto cell = std::hash<std::string_view>{}(chart.id());
    return (feature ^ (cell + 0x9e3779b97f4a7c15ULL + (feature << 6U) + (feature >> 2U))) * 31U +
        static_cast<unsigned>(kind);
}

std::uint64_t visibilityKey(const Chart& chart, const LayoutRange& range) {
    return visibilityKey(chart, range.visibility.feature ? range.visibility.feature : range.group, range.kind);
}

struct Upload {
    Page* page{};
    std::span<const Vertex> vertices;
    VkBufferCopy copy{};
};

struct Frame {
    VkCommandBuffer commands{};
    VkSemaphore imageAvailable{};
    VkFence ready{};
    Buffer staging;
    Buffer overlayVertices;
    // Each mapped buffer is written only after its frame fence has completed.
    std::unordered_map<std::uint32_t, std::uint64_t> overlayMeshRevisions;
    std::unordered_map<OverlayId, std::uint32_t> packedOverlayOffsets;
    bool packedOverlays{};
    std::uint64_t overlayGeneration{};
    std::uint64_t serial{};
    std::vector<TerrainTileId> profiledTerrainUploads;
    terrain_trace::TimePoint terrainSubmitted{};
    std::uint64_t profiledTerrainFrame{};
    bool gpuTimePending{};
};

std::optional<std::uint32_t> overlayVertexStart(const Frame& frame, const OverlayDraw& draw) {
    if (frame.packedOverlays) {
        const auto start = frame.packedOverlayOffsets.find(draw.id);
        if (start == frame.packedOverlayOffsets.end()) return {};
        return start->second;
    }
    return draw.firstVertex;
}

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
double millis(Clock::duration duration) { return std::chrono::duration<double, std::milli>(duration).count(); }

struct Profile {
    std::size_t frames{}, draws{}, gpuFrames{}, reliefUploads{}, terrainTriangles{};
    std::size_t stalls{};
    double cpu{}, wait{}, tiles{}, record{}, present{}, gpu{}, slowest{}, slowestGpu{}, reliefUpload{};
    VkDeviceSize geometry{}, basemapGeometry{}, staging{}, multisample{}, reliefUploadBytes{};
    VkDeviceSize vectorUploadBytes{};
    double annotationLayout{};
    std::vector<double> frameTimes{};
    std::vector<double> gpuTimes{};
};

void sampleFrameTime(std::vector<double>& samples, double duration, std::size_t frame) {
    constexpr std::size_t capacity = 16'384;
    if (samples.size() < capacity) samples.push_back(duration);
    else samples[frame % capacity] = duration;
}

// The value below which the given fraction of the samples fall.
double percentile(std::vector<double> values, double fraction) {
    if (values.empty()) return 0;
    const auto rank = static_cast<std::size_t>(std::ceil(fraction * values.size())) - 1;
    const auto position = values.begin() + static_cast<std::ptrdiff_t>(std::min(rank, values.size() - 1));
    std::ranges::nth_element(values, position);
    return *position;
}

// A render pass and its pipelines for one attachment configuration.
struct PipelineSet {
    VkFormat format{VK_FORMAT_UNDEFINED};
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    VkFormat depth{VK_FORMAT_UNDEFINED};
    VkRenderPass renderPass{};
    VkPipeline chart{}, raster{}, reliefFill{}, reliefChartFill{};
    VkPipeline terrain{}, terrainShade{};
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
};

struct RasterTransform {
    std::array<std::array<float, 2>, 4> corners;
    std::array<float, 2> textureStart;
    std::array<float, 2> textureEnd;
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

constexpr auto terrainRefinementDuration = std::chrono::milliseconds(40);
constexpr auto terrainSourceTransitionDuration = std::chrono::milliseconds(100);
constexpr auto terrainStartupStagingDuration = std::chrono::milliseconds(48);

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

constexpr int wholeTerrainTile = 4;
constexpr std::uint32_t terrainIndicesPerQuadrant = HeightTile::intervals * HeightTile::intervals * 6 / 4;
constexpr std::uint32_t parentIndicesPerQuadrant = terrainIndicesPerQuadrant / 4;
static_assert(HeightTile::intervals % 4 == 0);
enum class TerrainEdge : std::uint32_t { natural, collapse, pin };
enum class TerrainReclaim { inactive, detail, fallback };
enum class TerrainStartup { awaitingRoot, staging, blending, complete };
enum class ChartGeometryLimit { none, other, coverage };

std::array<std::int32_t, 4> terrainGridBounds(int quadrant) {
    const auto intervals = HeightTile::intervals;
    if (quadrant == wholeTerrainTile) return {0, 0, intervals, intervals};
    const auto half = intervals / 2;
    const auto west = (quadrant % 2) * half;
    const auto north = (quadrant / 2) * half;
    return {west, north, west + half, north + half};
}

TerrainTileId terrainChild(TerrainTileId id, int quadrant) {
    return {id.zoom + 1, id.x * 2 + quadrant % 2, id.y * 2 + quadrant / 2};
}

TerrainTileId terrainParent(TerrainTileId id) {
    return {id.zoom - 1, id.x / 2, id.y / 2};
}

TerrainTileId terrainRegion(const TerrainDraw& draw) {
    return draw.quadrant == wholeTerrainTile ? draw.id : terrainChild(draw.id, draw.quadrant);
}

bool terrainIntersectsViewport(TerrainTileId id, Bounds viewport) {
    auto bounds = terrainTileBounds(id);
    const auto shift = std::round((viewport.center().x - bounds.center().x) / worldWidth) * worldWidth;
    bounds.west += shift;
    bounds.east += shift;
    return bounds.intersects(viewport);
}

std::uint32_t terrainIndexCount(const TerrainDraw& draw) {
    const auto quadrant = draw.parentGrid ? parentIndicesPerQuadrant : terrainIndicesPerQuadrant;
    return (draw.quadrant == wholeTerrainTile ? 4 : 1) * quadrant;
}

bool terrainUsesParentGrid(const TerrainDraw& draw, TerrainLodCamera eye) {
    if (draw.id.zoom == 0 || draw.sourceContributes || draw.startupBlend || draw.pinnedCorners != 0) return false;
    bool admissionUsesParent = draw.admissionMorph == 1.0F &&
        draw.cornerAdmissions == std::numeric_limits<std::uint32_t>::max();
    for (unsigned side = 0; side < 4; ++side) {
        const auto mode = static_cast<TerrainEdge>((draw.edgeModes >> (2 * side)) & 3U);
        if (mode == TerrainEdge::pin) return false;
        admissionUsesParent &= mode == TerrainEdge::collapse || ((draw.edgeAdmissions >> (8 * side)) & 255U) == 255U;
    }
    // Leave a margin for the single-precision shader's lattice and distance
    // arithmetic. Every knot must have reached the same parent surface.
    constexpr double distanceGuard = 1.0001;
    return admissionUsesParent || terrainLodDistance(eye, terrainTileBounds(terrainRegion(draw))) >=
        distanceGuard * terrainLodEnd(draw.id.zoom);
}

// Compare the canonical overlap, including one sample on either side of
// the boundary for symmetric finite differences on both adjacent draws.
bool terrainBoundaryMatches(const HeightTile& tile, const HeightTile& next, int dx, int dy, bool sameTile = false) {
    constexpr int end = HeightTile::intervals;
    constexpr int halo = HeightTile::halo;
    const int x0 = dx > 0 ? end - halo : -halo;
    const int x1 = dx < 0 ? halo : end + halo;
    const int y0 = dy > 0 ? end - halo : -halo;
    const int y1 = dy < 0 ? halo : end + halo;
    const int shiftX = sameTile ? 0 : dx * end;
    const int shiftY = sameTile ? 0 : dy * end;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const auto a = HeightTile::sampleIndex(x, y);
            const auto b = HeightTile::sampleIndex(x - shiftX, y - shiftY);
            if (tile.elevations[a] != next.elevations[b] || tile.classification[a] != next.classification[b]) {
                return false;
            }
        }
    }
    return true;
}

bool completeTerrainTile(const HeightTile& tile) {
    for (int row = 0; row <= HeightTile::intervals; ++row) {
        const auto line = std::span(tile.elevations).subspan(HeightTile::sampleIndex(0, row), HeightTile::intervals + 1);
        if (std::ranges::find(line, HeightTile::noData) != line.end()) return false;
    }
    return true;
}

bool visuallyEquivalentTerrain(const HeightTile& tile, const HeightTile& parent, Bounds viewport,
                               const ReliefProjection& projection, double metresPerPixel) {
    constexpr int last = HeightTile::intervals;
    const auto bounds = terrainTileBounds(tile.id);
    const auto step = (bounds.east - bounds.west) / last;
    const auto shift = std::round((viewport.center().x - bounds.center().x) / worldWidth) * worldWidth;
    const Bounds shifted{bounds.west + shift, bounds.south, bounds.east + shift, bounds.north};
    if (!shifted.intersects(viewport)) return true;
    const auto knot = [](double offset) {
        return static_cast<int>(std::clamp(offset, 0.0, static_cast<double>(last)));
    };
    const auto x0 = knot(std::floor((viewport.west - shifted.west) / step));
    const auto x1 = knot(std::ceil((viewport.east - shifted.west) / step));
    const auto y0 = knot(std::floor((shifted.north - viewport.north) / step));
    const auto y1 = knot(std::ceil((shifted.north - viewport.south) / step));
    // Bound displacement in the visible projection and slope changes at the
    // finer grid spacing. A change in classification always keeps its morph.
    const auto tolerance = std::min(0.25 * metresPerPixel / std::max(0.3, std::abs(projection.sine)), 0.01 * step);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            if (terrainProjectedKnotError(tile, parent, x, y, shifted.north, step, projection) > tolerance) return false;
        }
    }
    return true;
}

constexpr std::array<std::array<int, 2>, 4> terrainCornerSides{{{0, 3}, {0, 1}, {1, 2}, {2, 3}}};
constexpr std::array<std::array<int, 2>, 4> terrainCornerAxes{{{0, 1}, {2, 1}, {2, 3}, {0, 3}}};

std::pair<int, int> terrainCornerKey(const TerrainDraw& draw, std::size_t corner) {
    constexpr int intervals = HeightTile::intervals;
    constexpr int worldColumns = (1 << maximumTerrainZoom) * intervals;
    const auto grid = terrainGridBounds(draw.quadrant);
    const int x = draw.id.x * intervals + grid[terrainCornerAxes[corner][0]];
    const int y = draw.id.y * intervals + grid[terrainCornerAxes[corner][1]];
    const auto shift = maximumTerrainZoom - draw.id.zoom;
    return {(x << shift) % worldColumns, y << shift};
}

double terrainAdmission(std::uint32_t packed, int index) {
    return static_cast<double>((packed >> (8 * index)) & 255U) / 255.0;
}

double overlayTerrainMorph(const OverlayTerrainPatch& patch, const std::array<std::int32_t, 4>& grid,
                           int x, int y, TerrainLodCamera camera, Point position) {
    const auto zoom = patch.tile->id.zoom;
    if (zoom == 0) return 0.0;
    const auto blend = patch.startupRoot ? static_cast<double>(patch.replacementPhase) / 65535.0 : 1.0;
    const auto distance = terrainLodMorphFactor(terrainLodDistance(camera, position), zoom) * blend;
    const bool west = x == grid[0];
    const bool east = x == grid[2];
    const bool north = y == grid[1];
    const bool south = y == grid[3];
    if ((west || east) && (north || south)) {
        const auto corner = north ? (west ? 0 : 1) : (west ? 3 : 2);
        if (patch.pinnedCorners & (1U << corner)) return 0.0;
        return std::max(distance, terrainAdmission(patch.cornerAdmissions, corner));
    }
    const auto side = y == grid[1] ? 0 : x == grid[2] ? 1 : y == grid[3] ? 2 : x == grid[0] ? 3 : -1;
    if (side < 0) return std::max(distance, static_cast<double>(patch.admissionMorph));
    switch (static_cast<TerrainEdge>((patch.edgeModes >> (2 * side)) & 3U)) {
        case TerrainEdge::collapse: return 1.0;
        case TerrainEdge::pin: return 0.0;
        default: return std::max(distance, terrainAdmission(patch.edgeAdmissions, side));
    }
}

double terrainShoreline(TerrainSurface material, double elevation) {
    if (material == TerrainSurface::land) return std::max(std::abs(elevation), 1.0);
    if (material == TerrainSurface::water || material == TerrainSurface::drying) return -std::abs(elevation);
    return elevation;
}

std::optional<double> sampleOverlayTerrain(const OverlayTerrainPatch& patch, Point position,
                                           const ReliefProjection& projection, TerrainLodCamera camera,
                                           const ReliefStyle& style) {
    constexpr auto intervals = HeightTile::intervals;
    const auto bounds = terrainTileBounds(patch.tile->id);
    const auto step = (bounds.east - bounds.west) / intervals;
    const Point origin{bounds.west + patch.shift, bounds.north};
    const Point probe{(position.x - origin.x) / step, (origin.y - position.y) / step};
    const auto grid = terrainGridBounds(patch.quadrant);
    constexpr double epsilon = 1e-8;
    if (probe.x < grid[0] - epsilon || probe.x > grid[2] + epsilon ||
        probe.y < grid[1] - epsilon || probe.y > grid[3] + epsilon) return {};

    struct Sample { Point grid; double height, shoreline; };
    const auto surface = [&](const HeightTile& tile, const HeightTile* previous, std::size_t index, double northing) {
        const auto z = tile.elevations[index];
        auto height = projection.height(z, northing);
        auto shoreline = terrainShoreline(tile.classification[index], z);
        if (previous) {
            const auto oldElevation = previous->elevations[index];
            const auto factor = static_cast<double>(patch.replacementPhase) / 65535.0;
            height = std::lerp(projection.height(oldElevation, northing), height, factor);
            shoreline = std::lerp(terrainShoreline(previous->classification[index], oldElevation), shoreline, factor);
        }
        return std::pair{height, shoreline};
    };
    const auto vertex = [&](int x, int y) {
        const auto northing = origin.y - y * step;
        const auto morph = overlayTerrainMorph(patch, grid, x, y, camera, {origin.x + x * step, northing});
        const auto [height, shoreline] = surface(*patch.tile, patch.previousTile.get(),
                                                  HeightTile::sampleIndex(x, y), northing);
        Sample sample{{x - (x % 2) * morph, y - (y % 2) * morph}, height, shoreline};
        if (morph > 0.0) {
            const auto id = patch.tile->id;
            const auto parentIndex = HeightTile::sampleIndex((id.x % 2) * (intervals / 2) + x / 2,
                                                            (id.y % 2) * (intervals / 2) + y / 2);
            const auto [parentHeight, parentShoreline] = surface(*patch.parent, patch.previousParent.get(),
                                                                parentIndex, northing + (y % 2) * step);
            sample.height = std::lerp(sample.height, parentHeight, morph);
            sample.shoreline = std::lerp(sample.shoreline, parentShoreline, morph);
        }
        if (patch.startupRoot) {
            const auto id = patch.tile->id;
            const auto rootScale = std::ldexp(1.0, -id.zoom);
            const Point rootGrid{(id.x * intervals + sample.grid.x) * rootScale,
                                 (id.y * intervals + sample.grid.y) * rootScale};
            const int rootX = std::min(intervals - 1, static_cast<int>(std::floor(rootGrid.x)));
            const int rootY = std::min(intervals - 1, static_cast<int>(std::floor(rootGrid.y)));
            const auto u = rootGrid.x - rootX;
            const auto v = rootGrid.y - rootY;
            const auto rootStep = worldWidth / intervals;
            const auto oldSurface = [&](int column, int row) {
                return surface(*patch.startupRoot, nullptr, HeightTile::sampleIndex(rootX + column, rootY + row),
                               worldWidth * 0.5 - (rootY + row) * rootStep);
            };
            const auto [ne, neShoreline] = oldSurface(1, 0);
            const auto [sw, swShoreline] = oldSurface(0, 1);
            const bool southeast = u + v > 1.0;
            const auto [opposite, oppositeShoreline] = oldSurface(southeast, southeast);
            const auto a = southeast ? 1.0 - v : u;
            const auto b = southeast ? 1.0 - u : v;
            const auto c = 1.0 - a - b;
            const auto phase = static_cast<double>(patch.replacementPhase) / 65535.0;
            sample.height = std::lerp(a * ne + b * sw + c * opposite, sample.height, phase);
            sample.shoreline = std::lerp(a * neShoreline + b * swShoreline + c * oppositeShoreline,
                                         sample.shoreline, phase);
        }
        return sample;
    };

    // Odd knots only move one interval west or north, so at most four
    // nearby cells can contribute to the sample after the CDLOD morph.
    const auto x = std::clamp(static_cast<int>(std::floor(probe.x)), grid[0], grid[2] - 1);
    const auto y = std::clamp(static_cast<int>(std::floor(probe.y)), grid[1], grid[3] - 1);
    const auto lastX = std::min(x + 1, grid[2] - 1);
    const auto lastY = std::min(y + 1, grid[3] - 1);
    std::array<std::array<Sample, 3>, 3> samples{};
    for (int row = y; row <= lastY + 1; ++row) {
        for (int column = x; column <= lastX + 1; ++column) {
            samples[row - y][column - x] = vertex(column, row);
        }
    }
    std::optional<double> highest;
    const auto sampleTriangle = [&](const Sample& a, const Sample& b, const Sample& c) {
        const auto determinant = [](Point u, Point v) { return u.x * v.y - u.y * v.x; };
        const Point ab{b.grid.x - a.grid.x, b.grid.y - a.grid.y};
        const Point ac{c.grid.x - a.grid.x, c.grid.y - a.grid.y};
        const Point ap{probe.x - a.grid.x, probe.y - a.grid.y};
        const auto area = determinant(ab, ac);
        if (std::abs(area) < epsilon) return;
        const auto v = determinant(ap, ac) / area;
        const auto w = determinant(ab, ap) / area;
        const auto u = 1.0 - v - w;
        if (std::min({u, v, w}) < -epsilon) return;
        const auto land = (a.shoreline * u + b.shoreline * v + c.shoreline * w) > 0.0;
        if (!(land ? style.showLand : style.showWater)) return;
        const auto height = a.height * u + b.height * v + c.height * w;
        if (!highest || height > *highest) highest = height;
    };
    for (int row = 0; row <= lastY - y; ++row) {
        for (int column = 0; column <= lastX - x; ++column) {
            const auto& nw = samples[row][column];
            const auto& ne = samples[row][column + 1];
            const auto& sw = samples[row + 1][column];
            const auto& se = samples[row + 1][column + 1];
            sampleTriangle(nw, ne, sw);
            sampleTriangle(ne, sw, se);
        }
    }
    return highest;
}

[[nodiscard]] bool shadesChart(View view) {
    return view.relief.mode == ReliefPresentation::shaded;
}

enum class DrawPass { chart, raster, reliefFill, reliefChartFill, terrain, terrainShade };

static_assert(sizeof(ChartTransform) == 68);
static_assert(sizeof(RasterTransform) == 48);
static_assert(sizeof(TerrainTransform) == 128);
static_assert(offsetof(TerrainTransform, sunDirection) == 64);
static_assert(offsetof(TerrainTransform, lodEyeOffset) == 96);
static_assert(offsetof(TerrainTransform, patchAdmission) == 112);
static_assert(offsetof(TerrainTransform, latticeOrigin) == 120);
// Keep the CDLOD constants shared with terrain.vert in sync.
static_assert(worldWidth == 40075016.68557849 && terrainLodMorphStart == 0.75);
double dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}

Bounds annotationBounds(const VisibleTile& draw, View view, ViewBasis basis, bool uprightOffsets = true) {
    const Point origin{draw.tile->origin.x + draw.shift, draw.tile->origin.y};
    const auto vertices = std::span{draw.tile->vertices}.subspan(draw.firstVertex, draw.vertexCount);
    Bounds bounds;
    for (const auto& vertex : vertices) {
        bounds.include(annotationPixel(vertex, origin, view, basis, uprightOffsets));
    }
    return bounds;
}

double cross(Point a, Point b) {
    return a.x * b.y - a.y * b.x;
}

Point minus(Point a, Point b) {
    return {a.x - b.x, a.y - b.y};
}

double triangleDistance(const std::array<Point, 3>& corners, const Vertex* vertices,
                        Point probe, double tolerance, const PickAlpha* atlas) {
    const auto noHit = std::numeric_limits<double>::infinity();
    Bounds bounds;
    for (Point corner : corners) bounds.include(corner);
    if (probe.x < bounds.west - tolerance || probe.x > bounds.east + tolerance ||
        probe.y < bounds.south - tolerance || probe.y > bounds.north + tolerance) return noHit;
    const auto a = minus(corners[1], corners[0]);
    const auto b = minus(corners[2], corners[0]);
    const double area = cross(a, b);
    if (std::abs(area) < 1e-10) return noHit;
    if (((vertices[0].rgba | vertices[1].rgba | vertices[2].rgba) >> 24U) == 0) return noHit;
    const bool textured = vertices[0].u >= 0;
    if (textured && !atlas) return noHit;
    const auto painted = [&](Point sample) {
        const auto offset = minus(sample, corners[0]);
        const double w1 = cross(offset, b) / area;
        const double w2 = cross(a, offset) / area;
        const double w0 = 1 - w1 - w2;
        if (std::min({w0, w1, w2}) < -1e-8) return false;
        if (!textured) return true;
        const double u = w0 * vertices[0].u + w1 * vertices[1].u + w2 * vertices[2].u;
        const double v = w0 * vertices[0].v + w1 * vertices[1].v + w2 * vertices[2].v;
        return atlas->sample(u, v) > 0;
    };
    if (painted(probe)) return 0;
    double distance = noHit;
    // Solid geometry permits exact distance to the triangle edges. For glyphs,
    // sample only actual ink near the probe, excluding transparent padding.
    if (textured) {
        const int extent = static_cast<int>(std::ceil(tolerance));
        for (int y = -extent; y <= extent; ++y) {
            for (int x = -extent; x <= extent; ++x) {
                const double offset = std::hypot(x, y);
                if (offset <= tolerance && offset < distance && painted({probe.x + x, probe.y + y})) {
                    distance = offset;
                }
            }
        }
    } else {
        for (std::size_t i = 0; i < corners.size(); ++i) {
            const auto start = corners[i];
            const auto edge = minus(corners[(i + 1) % corners.size()], start);
            const auto fromStart = minus(probe, start);
            const auto edgeDistance = dot(edge, edge);
            if (edgeDistance == 0) continue;
            const auto along = std::clamp(dot(fromStart, edge) / edgeDistance, 0.0, 1.0);
            distance = std::min(distance, std::hypot(fromStart.x - along * edge.x, fromStart.y - along * edge.y));
        }
    }
    return distance <= tolerance ? distance : noHit;
}

} // namespace

class Renderer::Impl {
public:
    Impl(SDL_Window* window, RendererOptions options) : window_(window), options_(options), overlays_(options.resources) {}
    ~Impl();

    void initialize();
    void addChart(const Chart& chart);
    void addChart(std::shared_ptr<const Chart> chart);
    void removeChart(const Chart& chart);
    void setActiveCharts(std::span<const Chart* const> charts, std::optional<ChartRasterViewport> rasterViewport);
    void setBasemap(const BasemapRenderSet& basemap);
    void setBasemapPalette(ChartPalette palette);
    void setChartDisplay(ChartDisplay display) {
        if (display_ == display) return;
        if (display_.visibility != display.visibility) recentlyVisible_.clear();
        display_ = display;
        selectedView_.reset();
        basemapSelectedView_.reset();
        overlayView_.reset();
    }
    void setTerrainTiles(std::vector<std::shared_ptr<const HeightTile>> tiles, std::optional<bool> hierarchyPending);
    void setAtlas(const SymbolAtlas& atlas);
    void setRaster(const Raster& raster);
    void clearRaster();
    OverlayBatchResult applyOverlayBatch(OverlayBatch batch);
    [[nodiscard]] std::vector<OverlayHit> pickOverlays(Point point, double tolerance) const {
        auto hits = overlays_.pickPresented(point, tolerance);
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
    void setLayoutObstacles(std::span<const Bounds> pixels) {
        layoutObstacles_.assign(pixels.begin(), pixels.end());
        selectedView_.reset();
        overlayView_.reset();
    }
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
    bool draw(View view);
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
    void createDrawPipeline(VkFormat format, DrawPass pass, VkPipeline& output) const;
    bool createAttachment(AttachmentImage& attachment, VkFormat format, VkImageUsageFlags usage,
                          VkImageAspectFlags aspect);
    void destroyAttachment(AttachmentImage& attachment);
    void destroyImages();
    bool recreateSwapchain(int width, int height);
    void createImages();
    void createFramebuffers();
    void destroyFramebuffers();
    void chooseAttachments();
    void createBuffer(Buffer& buffer, VkDeviceSize capacity, BufferPurpose purpose,
                      Priority priority = currentJobPriority()) const;
    [[nodiscard]] std::unique_ptr<Texture> createWritableTexture(VkExtent2D extent, const SymbolAtlas* symbols,
                                                                 Priority priority,
                                                                 std::shared_ptr<TextureDescriptorPool> sharedPool = {},
                                                                 std::optional<TerrainTileId> terrainId = {}) const;
    [[nodiscard]] std::unique_ptr<Texture> createTexture(VkExtent2D extent, std::span<const std::uint8_t> rgba,
                                                        const SymbolAtlas* symbols = nullptr,
                                                        Priority priority = currentJobPriority()) const;
    [[nodiscard]] std::optional<std::uint32_t> memoryType(std::uint32_t allowed,
                                                          VkMemoryPropertyFlags flags) const;
    void selectTiles(View view, int width, int height);
    void selectChartAnnotations(const ViewFootprint& footprint, ViewBasis basis, Bounds screen, bool relief,
                                bool world, bool showLabels);
    [[nodiscard]] bool coveredByHigherChart(std::size_t chartIndex, Point anchor, Bounds viewport) const;
    void inspectAnnotation(const Chart& chart, LayoutKind kind, Bounds bounds, VisibilityCause cause,
                           double scaleLimit = 0);
    void prepareGeometry(Frame& frame, std::vector<RasterTextureKey>& inactiveRasters);
    void selectBasemap(View view, int width, int height);
    void prepareBasemap(Frame& frame, View view, int width, int height);
    void projectOverlays(View view, int width, int height, Point drawable);
    bool updateOverlayTerrain(View view);
    void retireUnusedOverlayTextures();
    void prepareOverlays(Frame& frame);
    void uploadOverlayImages(const Frame& frame);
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
    bool pollCompletedFrames();
    [[nodiscard]] std::size_t gpuUploadHeadroom() const;
    bool waitForSubmittedFrame(std::uint64_t lastUse);
    bool waitForRetiredTextures();
    void uploadTexture(VkCommandBuffer commands, Texture& texture,
                       VkPipelineStageFlags sampling = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) const;
    void uploadRaster(VkCommandBuffer commands);
    [[nodiscard]] std::optional<Bounds> chartRasterClip(View view) const;
    ChartRasterSelection selectChartRasters(View view, int width, int height);
    RasterTextureCache::iterator retireChartRasterTexture(RasterTextureCache::iterator item);
    bool reclaimRasterTextureBudget(std::vector<RasterTextureKey>& inactive);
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
    std::size_t recordRaster(VkCommandBuffer commands, const Texture& texture, Bounds bounds, View view, ViewBasis basis,
                             int width, int height, std::optional<Bounds> clip = {}) const;
    std::size_t recordNative(VkCommandBuffer commands, View view, ViewBasis basis, int width, int height,
                             std::span<const VisibleTile> draws, bool uprightOffsets = false,
                             bool reliefFill = false, const Texture* palette = nullptr,
                             bool protectDepth = false) const;
    std::size_t recordBackground(VkCommandBuffer commands, View view, ViewBasis basis, int width, int height,
                                  std::span<const VisibleTile> coastline, bool reliefFill) const;
    std::size_t recordOverlays(const Frame& frame, int width, int height) const;
    std::size_t recordChart(const Frame& frame, std::uint32_t image, View view,
                            int width, int height);
    void readGpuTime(std::size_t frame);
    void printProfile(double idleTime);
    void recordPresentation(VkCommandBuffer commands, VkImage image, bool capture) const;
    void completeSnapshot(const Frame& frame, View view, int width, int height);

    SDL_Window* window_;
    RendererOptions options_;
    ChartDisplay display_;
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
    VkPipeline pipeline_{};
    VkSampler textureSampler_{};
    VkDescriptorSetLayout textureDescriptors_{};
    VkDescriptorSetLayout symbolDescriptors_{};
    VkPipelineLayout rasterLayout_{};
    VkPipeline rasterPipeline_{};
    VkPipeline reliefFillPipeline_{};
    VkPipeline reliefChartFillPipeline_{};
    VkPipelineLayout terrainLayout_{};
    VkPipeline terrainPipeline_{};
    VkPipeline terrainShadePipeline_{};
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
    std::uint32_t background_{color(218, 226, 226)};
    std::unique_ptr<Texture> pendingRaster_;
    std::unique_ptr<Texture> activeRaster_;
    RasterTextureCache chartRasterTextures_;
    std::vector<ChartRasterDraw> chartRasterDraws_;
    std::optional<std::size_t> blockedChartRasterHeadroom_;
    std::optional<std::size_t> blockedChartGeometryHeadroom_;
    std::optional<std::uint64_t> blockedChartGeometryTerrain_;
    std::optional<std::uint64_t> blockedChartRasterTerrain_;
    ChartGeometryLimit chartGeometryLimit_{};
    std::optional<ChartRasterViewport> chartRasterViewport_;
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
    std::vector<Bounds> layoutObstacles_;
    std::vector<Bounds> chartLayoutObstacles_;
    std::vector<Bounds> overlayObstacles_;
    OverlayScene overlays_;
    std::vector<OverlayTerrainPatch> overlayTerrain_;
    std::optional<View> overlayView_;
    Point overlaySize_;
    Point overlayDrawable_;
    std::uint64_t overlayTerrainRevision_{};
    std::uint64_t overlayGeneration_{};
    GeometryActivity geometryActivity_;
    std::vector<OverlayId> limitedOverlays_;
    std::unordered_map<const OverlayImage*, std::unique_ptr<Texture>> overlayTextures_;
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

Renderer::Impl::~Impl() {
    if (device_) {
        const auto start = Clock::now();
        if (vkDeviceWaitIdle(device_) == VK_SUCCESS && terrain_trace::enabled()) {
            completedSerial_ = serial_;
            releaseCompletedTextures();
        }
        if (options_.profile) printProfile(millis(Clock::now() - start));
        vkDestroyQueryPool(device_, timestamps_, nullptr);
        destroyImages();
        PipelineSet active{{}, {}, {}, renderPass_, pipeline_, rasterPipeline_, reliefFillPipeline_,
                           reliefChartFillPipeline_, terrainPipeline_, terrainShadePipeline_};
        destroyPipelines(active);
        for (auto& set : pipelineSets_) destroyPipelines(set);
        vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        vkDestroyPipelineLayout(device_, rasterLayout_, nullptr);
        vkDestroyPipelineLayout(device_, terrainLayout_, nullptr);
        symbolTexture_.reset();
        basemapTexture_.reset();
        pendingRaster_.reset();
        activeRaster_.reset();
        chartRasterTextures_.clear();
        overlayTextures_.clear();
        retiredTextures_.clear();
        terrain_.clear();
        terrainDescriptors_.reset();
        terrainIndices_.reset();
        vkDestroyDescriptorSetLayout(device_, textureDescriptors_, nullptr);
        vkDestroyDescriptorSetLayout(device_, symbolDescriptors_, nullptr);
        vkDestroySampler(device_, textureSampler_, nullptr);
        pages_.clear();
        snapshotBuffer_.reset();
        for (auto& frame : frames_) {
            frame.staging.reset();
            frame.overlayVertices.reset();
            vkDestroyFence(device_, frame.ready, nullptr);
            vkDestroySemaphore(device_, frame.imageAvailable, nullptr);
        }
        vkDestroyCommandPool(device_, commandPool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (instance_) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        vkDestroyInstance(instance_, nullptr);
    }
}

void Renderer::Impl::initialize() {
    {
        const terrain_trace::Scope platform("vulkan_instance_initialization");
        createInstance();
    }
    {
        const terrain_trace::Scope device("vulkan_device_initialization");
        selectDevice();
        createDevice();
    }
    if (options_.profile) {
        std::uint32_t count{};
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &count, families.data());
        timestampBits_ = families[queues_.graphics].timestampValidBits;
        if (timestampBits_) {
            auto queries = vkInfo<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
            queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
            queries.queryCount = 2 * framesInFlight;
            check(vkCreateQueryPool(device_, &queries, nullptr, &timestamps_), "Vulkan profiling query pool creation");
        }
    }
    createFrames();
    createTextureResources();
}

void Renderer::Impl::addChart(const Chart& chart) {
    if (chart.atlas && !symbolAtlasLoaded_) setAtlas(*chart.atlas);
    charts_.try_emplace(&chart, chartTiles(chart));
}

void Renderer::Impl::addChart(std::shared_ptr<const Chart> chart) {
    if (!chart) return;
    addChart(*chart);
    const auto* reference = chart.get();
    presentedGeometryDirty_ |= chartOwners_.try_emplace(reference, std::move(chart)).second;
}

void Renderer::Impl::setActiveCharts(std::span<const Chart* const> charts,
                                    std::optional<ChartRasterViewport> rasterViewport) {
    std::vector<const ChartTiles*> active;
    active.reserve(charts.size());
    for (const auto* chart : charts) {
        if (const auto found = charts_.find(chart); found != charts_.end()) active.push_back(&found->second);
    }
    chartRasterViewport_ = rasterViewport;
    if (active == active_) return;
    // The cached tile selection belongs to the previous plan.
    active_ = std::move(active);
    visible_.clear();
    selectedView_.reset();
    ++overlayTerrainRevision_;
    overlayView_.reset();
}

void Renderer::Impl::setBasemap(const BasemapRenderSet& basemap) {
    if (basemap_ == basemap) return;
    std::unordered_set<const Chart*> keep;
    keep.reserve(basemap.pages.size());
    for (const auto& page : basemap.pages) keep.insert(page.geometry.get());
    // Pending GPU submissions retain their buffers through lastUse. CPU
    // pointers belong only to this set and cannot survive a page replacement.
    basemapVisible_.clear();
    basemapDraws_.clear();
    basemapGroups_.clear();
    supersededBasemapPages_.clear();
    presentedBasemapPages_.clear();
    uploads_.clear();
    for (const auto& page : basemap_.pages) {
        if (keep.contains(page.geometry.get())) continue;
        for (const auto& tile : page.geometry->tiles) forgetTile(tile);
    }
    basemap_ = basemap;
    basemapSelectedView_.reset();
    if (!basemap_.pages.empty() && basemapPalette_ != requestedBasemapPalette_) {
        setBasemapPalette(requestedBasemapPalette_);
    }
}

void Renderer::Impl::setBasemapPalette(ChartPalette palette) {
    requestedBasemapPalette_ = palette;
    if (basemap_.pages.empty() || basemapPalette_ == palette) return;
    SymbolAtlas colors;
    colors.rgba = {255, 255, 255, 255};
    colors.width = colors.height = 1;
    colors.palette.resize(paletteTokenCount);
    const auto basemap = basemapColors(palette);
    std::copy(basemap.begin(), basemap.end(), colors.palette.begin() + basemapWaterPaletteIndex);
    try {
        auto texture = createTexture({1, 1}, colors.rgba, &colors, Priority::visibleBasemap);
        if (basemapTexture_) retiredTextures_.push_back(std::move(basemapTexture_));
        basemapTexture_ = std::move(texture);
        basemapPalette_ = palette;
    } catch (const GpuBudgetExceeded&) {
        // The current palette remains usable under pressure.
    }
}

void Renderer::Impl::setAtlas(const SymbolAtlas& atlas) {
    // Chart geometry holds palette tokens, so a palette change replaces only
    // this texture and its token colors. Resident vertex buffers stay as they are.
    std::unique_ptr<Texture> texture;
    try {
        texture = createTexture({atlas.width, atlas.height}, atlas.rgba, &atlas);
        texture->pickAlpha = makePickAlpha(texture->extent, atlas.rgba, options_, ResourceKind::atlas);
    } catch (const GpuBudgetExceeded&) {
        std::clog << "Chart symbol atlas exceeds available managed Vulkan memory\n";
        return;
    }
    retiredTextures_.push_back(std::move(symbolTexture_));
    symbolTexture_ = std::move(texture);
    symbolAtlasLoaded_ = true;
    background_ = atlas.background;
}

void Renderer::Impl::removeChart(const Chart& chart) {
    const auto registered = charts_.find(&chart);
    if (registered == charts_.end()) return;
    std::erase(active_, &registered->second);
    charts_.erase(registered);

    // The last draw has already copied any upload spans into a staging buffer.
    // Keep GPU pages alive until their submission serial completes.
    visible_.clear();
    selectedView_.reset();
    ++overlayTerrainRevision_;
    overlayView_.reset();
    uploads_.clear();
    uploadBytes_ = 0;
    for (const auto& tile : chart.tiles) forgetTile(tile);
    // A presented page can cover a compatible new page while its upload waits.
    // Its shared owner lives in presentedView_ until the next successful frame.
    if (!chart.generation || !std::ranges::any_of(presentedView_.chartRasters, [&](const auto& raster) {
        return raster.chart.get() == &chart;
    })) {
        if (auto raster = chartRasterTextures_.extract(&chart)) {
            retiredTextures_.push_back(std::move(raster.mapped()));
        }
    }
    std::erase_if(chartRasterDraws_, [&chart](const auto& draw) { return draw.chart == &chart; });
    chartOwners_.erase(&chart);
}

void Renderer::Impl::forgetTile(const Tile& tile) {
    const auto entry = resident_.find(&tile);
    if (entry == resident_.end()) return;
    const auto index = entry->second.pageIndex;
    auto& pageTiles = entry->second.page->tiles;
    const auto* last = pageTiles.back();
    pageTiles[index] = last;
    resident_.at(last).pageIndex = index;
    pageTiles.pop_back();
    resident_.erase(entry);
}

void Renderer::Impl::createInstance() {
    unsigned count{};
    if (SDL_Vulkan_GetInstanceExtensions(window_, &count, nullptr) != SDL_TRUE) {
        sdlError("SDL Vulkan extension query");
    }
    std::vector<const char*> extensions(count);
    if (SDL_Vulkan_GetInstanceExtensions(window_, &count, extensions.data()) != SDL_TRUE) {
        sdlError("SDL Vulkan extension query");
    }
    auto application = vkInfo<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    application.pApplicationName = "NOAA ENC Chartplotter";
    application.apiVersion = VK_API_VERSION_1_0;
    auto configuration = vkInfo<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    configuration.pApplicationInfo = &application;
    configuration.enabledExtensionCount = count;
    configuration.ppEnabledExtensionNames = extensions.data();
    check(vkCreateInstance(&configuration, nullptr, &instance_), "Vulkan instance creation");
    if (SDL_Vulkan_CreateSurface(window_, instance_, &surface_) != SDL_TRUE) {
        sdlError("SDL Vulkan surface creation");
    }
}

void Renderer::Impl::selectDevice() {
    const auto devices = enumerate<VkPhysicalDevice>([&](auto* count, auto* values) {
        return vkEnumeratePhysicalDevices(instance_, count, values);
    }, "Vulkan physical device query");
    int bestScore = -1;
    for (const auto candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        int score{};
        switch (properties.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            score = 4;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            score = 3;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            score = 2;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            score = 0;
            break;
        default:
            score = 1;
            break;
        }
        if (score <= bestScore) {
            continue;
        }
        const auto extensions = enumerate<VkExtensionProperties>([&](auto* count, auto* values) {
            return vkEnumerateDeviceExtensionProperties(candidate, nullptr, count, values);
        }, "Vulkan device extension query");
        const auto hasSwapchain = std::ranges::any_of(extensions, [](const auto& extension) {
            return std::string_view(extension.extensionName) == VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        });
        if (!hasSwapchain) {
            continue;
        }
        const auto families = findQueues(candidate, surface_);
        if (families && !surfaceFormats(candidate, surface_).empty()) {
            bestScore = score;
            physical_ = candidate;
            deviceProperties_ = properties;
            queues_ = *families;
        }
    }
    if (!physical_) {
        throw std::runtime_error("No Vulkan device can render to this window");
    }
    vkGetPhysicalDeviceMemoryProperties(physical_, &memoryProperties_);
}

void Renderer::Impl::createDevice() {
    const float priority = 1.0F;
    const std::array indices{queues_.graphics, queues_.present};
    const std::uint32_t count = queues_.graphics == queues_.present ? 1 : 2;
    std::array<VkDeviceQueueCreateInfo, 2> queueInfo{};
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& info = queueInfo[index];
        info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        info.queueFamilyIndex = indices[index];
        info.queueCount = 1;
        info.pQueuePriorities = &priority;
    }
    constexpr const char* extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    auto configuration = vkInfo<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    configuration.queueCreateInfoCount = count;
    configuration.pQueueCreateInfos = queueInfo.data();
    configuration.enabledExtensionCount = 1;
    configuration.ppEnabledExtensionNames = &extension;
    check(vkCreateDevice(physical_, &configuration, nullptr, &device_), "Vulkan device creation");
    vkGetDeviceQueue(device_, queues_.graphics, 0, &graphicsQueue_);
    vkGetDeviceQueue(device_, queues_.present, 0, &presentQueue_);
}

void Renderer::Impl::createFrames() {
    auto pool = vkInfo<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = queues_.graphics;
    check(vkCreateCommandPool(device_, &pool, nullptr, &commandPool_), "Vulkan command pool creation");
    auto allocation = vkInfo<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    allocation.commandPool = commandPool_;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = static_cast<std::uint32_t>(frames_.size());
    std::array<VkCommandBuffer, framesInFlight> commands{};
    check(vkAllocateCommandBuffers(device_, &allocation, commands.data()), "Vulkan command allocation");
    auto fence = vkInfo<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    const auto semaphore = vkInfo<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    for (std::size_t index = 0; index < frames_.size(); ++index) {
        auto& frame = frames_[index];
        frame.commands = commands[index];
        check(vkCreateFence(device_, &fence, nullptr, &frame.ready), "Vulkan frame fence creation");
        check(vkCreateSemaphore(device_, &semaphore, nullptr, &frame.imageAvailable),
              "Vulkan image-available semaphore creation");
    }
}

void Renderer::Impl::createTextureResources() {
    auto sampler = vkInfo<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device_, &sampler, nullptr, &textureSampler_), "Vulkan chart texture sampler creation");

    const VkDescriptorSetLayoutBinding textureBinding{
        0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    auto descriptors = vkInfo<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    descriptors.bindingCount = 1;
    descriptors.pBindings = &textureBinding;
    check(vkCreateDescriptorSetLayout(device_, &descriptors, nullptr, &textureDescriptors_),
          "Vulkan chart texture descriptor layout creation");
    const std::array symbolBindings{textureBinding, VkDescriptorSetLayoutBinding{
        1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}};
    descriptors.bindingCount = static_cast<std::uint32_t>(symbolBindings.size());
    descriptors.pBindings = symbolBindings.data();
    check(vkCreateDescriptorSetLayout(device_, &descriptors, nullptr, &symbolDescriptors_),
          "Vulkan symbol atlas descriptor layout creation");

    VkPushConstantRange pushConstants{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(ChartTransform)};
    auto layout = vkInfo<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &symbolDescriptors_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &pushConstants;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &pipelineLayout_), "Vulkan chart pipeline layout creation");
    layout.pSetLayouts = &textureDescriptors_;
    pushConstants.size = sizeof(RasterTransform);
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &rasterLayout_),
          "Vulkan raster pipeline layout creation");
    pushConstants = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(TerrainTransform)};
    const std::array terrainDescriptors{textureDescriptors_, textureDescriptors_, textureDescriptors_, textureDescriptors_};
    layout.setLayoutCount = terrainDescriptors.size();
    layout.pSetLayouts = terrainDescriptors.data();
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &terrainLayout_),
          "Vulkan terrain pipeline layout creation");

    // Without an atlas, palette tokens map to themselves.
    SymbolAtlas blank;
    blank.rgba = {255, 255, 255, 255};
    blank.width = blank.height = 1;
    blank.background = background_;
    symbolTexture_ = createTexture({1, 1}, blank.rgba, &blank);
    symbolTexture_->pickAlpha = makePickAlpha(symbolTexture_->extent, blank.rgba, options_, ResourceKind::atlas);
}

VkSampleCountFlagBits Renderer::Impl::sampleCount(VkFormat format, VkExtent2D extent) const {
    const unsigned limit = options_.samples ? options_.samples :
        deviceProperties_.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4U : 1U;
    if (limit == 1) return VK_SAMPLE_COUNT_1_BIT;
    VkImageFormatProperties properties{};
    const auto result = vkGetPhysicalDeviceImageFormatProperties(
        physical_, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, 0, &properties);
    if (result != VK_SUCCESS || extent.width > properties.maxExtent.width ||
        extent.height > properties.maxExtent.height) {
        return VK_SAMPLE_COUNT_1_BIT;
    }
    const auto supported = properties.sampleCounts & deviceProperties_.limits.framebufferColorSampleCounts;
    for (const auto count : {VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_2_BIT}) {
        if (static_cast<unsigned>(count) <= limit && (supported & count)) {
            return count;
        }
    }
    return VK_SAMPLE_COUNT_1_BIT;
}

VkFormat Renderer::Impl::depthFormat(VkSampleCountFlagBits samples, VkExtent2D extent) const {
    if (!(deviceProperties_.limits.framebufferDepthSampleCounts & samples)) return VK_FORMAT_UNDEFINED;
    for (const auto format : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM}) {
        VkImageFormatProperties properties{};
        if (vkGetPhysicalDeviceImageFormatProperties(
                physical_, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT,
                0, &properties) == VK_SUCCESS && (properties.sampleCounts & samples) &&
            extent.width <= properties.maxExtent.width && extent.height <= properties.maxExtent.height) {
            return format;
        }
    }
    return VK_FORMAT_UNDEFINED;
}

void Renderer::Impl::destroyPipelines(PipelineSet& set) const {
    for (auto pipeline : {set.chart, set.raster, set.reliefFill, set.reliefChartFill,
                          set.terrain, set.terrainShade}) {
        vkDestroyPipeline(device_, pipeline, nullptr);
    }
    vkDestroyRenderPass(device_, set.renderPass, nullptr);
    set = {};
}

void Renderer::Impl::createPipeline(VkFormat format) {
    const terrain_trace::Scope preparation("vulkan_render_pass_preparation");
    // Swapchain changes can alter the supported attachment configuration.
    if (renderPass_) {
        pipelineSets_.push_back({pipelineFormat_, pipelineSamples_, pipelineDepth_, renderPass_, pipeline_,
                                 rasterPipeline_, reliefFillPipeline_, reliefChartFillPipeline_,
                                 terrainPipeline_, terrainShadePipeline_});
    }
    pipeline_ = {};
    rasterPipeline_ = {};
    reliefFillPipeline_ = {};
    reliefChartFillPipeline_ = {};
    terrainPipeline_ = {};
    terrainShadePipeline_ = {};
    renderPass_ = {};
    pipelineFormat_ = format;
    pipelineSamples_ = samples_;
    pipelineDepth_ = depthFormat_;
    const auto cached = std::ranges::find_if(pipelineSets_, [&](const PipelineSet& set) {
        return set.format == format && set.samples == samples_ && set.depth == depthFormat_;
    });
    if (cached != pipelineSets_.end()) {
        renderPass_ = cached->renderPass;
        pipeline_ = cached->chart;
        rasterPipeline_ = cached->raster;
        reliefFillPipeline_ = cached->reliefFill;
        reliefChartFillPipeline_ = cached->reliefChartFill;
        terrainPipeline_ = cached->terrain;
        terrainShadePipeline_ = cached->terrainShade;
        pipelineSets_.erase(cached);
        if ((pendingRaster_ || activeRaster_) && !rasterPipeline_) {
            createDrawPipeline(format, DrawPass::raster, rasterPipeline_);
        }
        return;
    }
    // A surface format change leaves sets for the old format unusable.
    std::erase_if(pipelineSets_, [&](PipelineSet& set) {
        if (set.format == format) return false;
        destroyPipelines(set);
        return true;
    });

    VkAttachmentDescription colorAttachment{};
    colorAttachment.format = format;
    colorAttachment.samples = samples_;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    auto resolveAttachment = colorAttachment;
    resolveAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    resolveAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;
    if (multisampled) {
        // Present and read back the resolved image. The multisample color
        // attachment is transient and never needs to be stored on its own.
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }
    const bool hasDepth = depthFormat_ != VK_FORMAT_UNDEFINED;
    auto depthAttachment = colorAttachment;
    depthAttachment.format = depthFormat_;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const std::array attachments{colorAttachment, multisampled ? resolveAttachment : depthAttachment, depthAttachment};
    const VkAttachmentReference colorReference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference resolveReference{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depthReference{multisampled ? 2U : 1U, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;
    subpass.pResolveAttachments = multisampled ? &resolveReference : nullptr;
    subpass.pDepthStencilAttachment = hasDepth ? &depthReference : nullptr;
    // Each transient attachment is shared by successive frames on this queue.
    // Serialize its previous reads and writes before clearing it again.
    VkSubpassDependency dependency{
        VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        multisampled ? VkAccessFlags{VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT} : 0U,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, 0};
    if (hasDepth) {
        constexpr auto depthStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto depthAccess = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dependency.srcStageMask |= depthStages;
        dependency.dstStageMask |= depthStages;
        dependency.srcAccessMask |= depthAccess;
        dependency.dstAccessMask |= depthAccess;
    }
    auto renderPass = vkInfo<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    renderPass.attachmentCount = 1U + multisampled + hasDepth;
    renderPass.pAttachments = attachments.data();
    renderPass.subpassCount = 1;
    renderPass.pSubpasses = &subpass;
    renderPass.dependencyCount = 1;
    renderPass.pDependencies = &dependency;
    check(vkCreateRenderPass(device_, &renderPass, nullptr, &renderPass_), "Vulkan chart render pass creation");
    createDrawPipeline(format, DrawPass::chart, pipeline_);
    if (pendingRaster_ || activeRaster_) {
        createDrawPipeline(format, DrawPass::raster, rasterPipeline_);
    }
}

void Renderer::Impl::createDrawPipeline(VkFormat format, DrawPass pass, VkPipeline& output) const {
    const auto started = terrain_trace::now();
    using Words = std::span<const std::uint32_t>;
    const bool rasterOverlay = pass == DrawPass::raster;
    const bool reliefChartFill = pass == DrawPass::reliefChartFill;
    const bool reliefFill = pass == DrawPass::reliefFill || reliefChartFill;
    const bool terrainShade = pass == DrawPass::terrainShade;
    const bool terrain = pass == DrawPass::terrain || terrainShade;
    const Shader vertex(device_, terrain ? Words(terrain_vert_spv) :
                        rasterOverlay ? Words(raster_vert_spv) : Words(chart_vert_spv));
    const Shader fragment(device_, terrain ? Words(terrain_frag_spv) :
                          rasterOverlay ? Words(raster_frag_spv) : Words(chart_frag_spv));
    const VkBool32 srgbTarget = srgbFormat(format);
    const VkSpecializationMapEntry map{0, 0, sizeof(srgbTarget)};
    const VkSpecializationInfo specialization{1, &map, sizeof(srgbTarget), &srgbTarget};
    const std::array<VkBool32, 2> fillConstants{srgbTarget, VK_TRUE};
    const std::array fillMap{map, VkSpecializationMapEntry{1, sizeof(VkBool32), sizeof(VkBool32)}};
    const VkSpecializationInfo fillSpecialization{2, fillMap.data(), sizeof(fillConstants), fillConstants.data()};
    const std::array<VkBool32, 2> terrainConstants{srgbTarget, terrainShade ? VK_TRUE : VK_FALSE};
    const VkSpecializationInfo terrainSpecialization{2, fillMap.data(), sizeof(terrainConstants), terrainConstants.data()};
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex.module;
    stages[0].pName = "main";
    stages[0].pSpecializationInfo = rasterOverlay || terrain ? nullptr : &specialization;
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment.module;
    stages[1].pName = "main";
    stages[1].pSpecializationInfo = terrain ? &terrainSpecialization :
        pass == DrawPass::reliefFill ? &fillSpecialization : &specialization;

    const VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const std::array<VkVertexInputAttributeDescription, 5> attributes{{
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, x)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, offsetX)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, rgba)},
        {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, u)},
        {4, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, offsetScale)},
    }};
    auto vertexInput = vkInfo<VkPipelineVertexInputStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    if (!rasterOverlay && !terrain) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &binding;
        vertexInput.vertexAttributeDescriptionCount = attributes.size();
        vertexInput.pVertexAttributeDescriptions = attributes.data();
    }
    auto assembly = vkInfo<VkPipelineInputAssemblyStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = rasterOverlay ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
        : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = vkInfo<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    auto raster = vkInfo<VkPipelineRasterizationStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1.0F;
    auto multisample = vkInfo<VkPipelineMultisampleStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    multisample.rasterizationSamples = samples_;
    auto depth = vkInfo<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    depth.depthTestEnable = terrain || reliefFill;
    depth.depthWriteEnable = terrain || reliefChartFill;
    depth.depthCompareOp = reliefChartFill ? VK_COMPARE_OP_LESS_OR_EQUAL :
                          reliefFill ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.blendEnable = VK_TRUE;
    attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    if (terrainShade) {
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    }
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    auto blend = vkInfo<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const std::array states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dynamic = vkInfo<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = static_cast<std::uint32_t>(states.size());
    dynamic.pDynamicStates = states.data();
    auto pipeline = vkInfo<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    pipeline.stageCount = static_cast<std::uint32_t>(stages.size());
    pipeline.pStages = stages.data();
    pipeline.pVertexInputState = &vertexInput;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &viewport;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &multisample;
    pipeline.pDepthStencilState = depthFormat_ != VK_FORMAT_UNDEFINED ? &depth : nullptr;
    pipeline.pColorBlendState = &blend;
    pipeline.pDynamicState = &dynamic;
    pipeline.layout = terrain ? terrainLayout_ : rasterOverlay ? rasterLayout_ : pipelineLayout_;
    pipeline.renderPass = renderPass_;
    check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &output),
          "Vulkan chart pipeline creation");
    terrain_trace::duration("vulkan_graphics_pipeline_creation", started, {}, static_cast<int>(pass));
}

void Renderer::Impl::destroyFramebuffers() {
    for (auto& image : images_) {
        vkDestroyFramebuffer(device_, image.framebuffer, nullptr);
        image.framebuffer = {};
    }
    destroyAttachment(multisampleColor_);
    destroyAttachment(depth_);
}

void Renderer::Impl::destroyImages() {
    destroyFramebuffers();
    for (auto& image : images_) {
        vkDestroySemaphore(device_, image.presentReady, nullptr);
        vkDestroyImageView(device_, image.view, nullptr);
    }
    images_.clear();
    vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = {};
}

bool Renderer::Impl::prepareDrawable() {
    if (!swapchainDirty_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED)) return false;
    int width{}, height{}, drawableWidth{}, drawableHeight{};
    SDL_GetWindowSize(window_, &width, &height);
    SDL_Vulkan_GetDrawableSize(window_, &drawableWidth, &drawableHeight);
    return width > 0 && height > 0 && drawableWidth > 0 && drawableHeight > 0 &&
        recreateSwapchain(drawableWidth, drawableHeight);
}

bool Renderer::Impl::recreateSwapchain(int width, int height) {
    const terrain_trace::Scope preparation("vulkan_swapchain_preparation");
    VkSurfaceCapabilitiesKHR capabilities{};
    check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &capabilities),
          "Vulkan surface capabilities query");
    auto extent = capabilities.currentExtent;
    if (extent.width == std::numeric_limits<std::uint32_t>::max()) {
        extent.width = std::clamp(static_cast<std::uint32_t>(width), capabilities.minImageExtent.width,
                                  capabilities.maxImageExtent.width);
        extent.height = std::clamp(static_cast<std::uint32_t>(height), capabilities.minImageExtent.height,
                                   capabilities.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        return false;
    }
    if (swapchain_) {
        check(vkDeviceWaitIdle(device_), "Vulkan swapchain retirement");
        completedSerial_ = serial_;
        destroyFramebuffers();
        destroyImages();
    }
    const auto surfaceFormat = selectFormat(surfaceFormats(physical_, surface_));
    auto info = vkInfo<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    info.surface = surface_;
    info.minImageCount = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount != 0) {
        info.minImageCount = std::min(info.minImageCount, capabilities.maxImageCount);
    }
    info.imageFormat = surfaceFormat.format;
    info.imageColorSpace = surfaceFormat.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    snapshotSupported_ = (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
                         surfaceFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                         snapshotFormat(surfaceFormat.format);
    if (snapshotSupported_) {
        info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    const std::array queueIndices{queues_.graphics, queues_.present};
    if (queueIndices[0] != queueIndices[1]) {
        info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        info.queueFamilyIndexCount = static_cast<std::uint32_t>(queueIndices.size());
        info.pQueueFamilyIndices = queueIndices.data();
    }
    info.preTransform = capabilities.currentTransform;
    for (auto alpha : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                       VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
        if (capabilities.supportedCompositeAlpha & alpha) {
            info.compositeAlpha = alpha;
            break;
        }
    }
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (options_.mailbox) {
        const auto modes = enumerate<VkPresentModeKHR>([&](auto* count, auto* values) {
            return vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, count, values);
        }, "Vulkan present mode query");
        if (std::ranges::find(modes, VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) {
            info.presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        } else if (!mailboxReported_) {
            std::clog << "Vulkan mailbox presentation unavailable; using FIFO\n";
            mailboxReported_ = true;
        }
    }
    info.clipped = VK_TRUE;
    const auto result = vkCreateSwapchainKHR(device_, &info, nullptr, &swapchain_);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        return false;
    }
    check(result, "Vulkan swapchain creation");
    format_ = surfaceFormat.format;
    extent_ = extent;
    chooseAttachments();
    createImages();
    createFramebuffers();
    swapchainDirty_ = false;
    return true;
}

void Renderer::Impl::chooseAttachments() {
    auto samples = sampleCount(format_, extent_);
    auto depth = depthFormat(samples, extent_);
    if (depth == VK_FORMAT_UNDEFINED && samples != VK_SAMPLE_COUNT_1_BIT) {
        depth = depthFormat(VK_SAMPLE_COUNT_1_BIT, extent_);
        if (depth != VK_FORMAT_UNDEFINED) samples = VK_SAMPLE_COUNT_1_BIT;
    }
    if (!renderPass_ || pipelineFormat_ != format_ || samples != samples_ || depth != depthFormat_) {
        samples_ = samples;
        depthFormat_ = depth;
        createPipeline(format_);
    }
}

bool Renderer::Impl::createAttachment(AttachmentImage& attachment, VkFormat format, VkImageUsageFlags usage,
                                      VkImageAspectFlags aspect) {
    const auto available = [](VkResult result, const char* operation) {
        if (gpuMemoryExhausted(result)) {
            return false;
        }
        check(result, operation);
        return true;
    };
    auto image = vkInfo<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = format;
    image.extent = {extent_.width, extent_.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = samples_;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = usage | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!available(vkCreateImage(device_, &image, nullptr, &attachment.image),
                   "Vulkan transient chart image creation")) {
        return false;
    }

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, attachment.image, &requirements);
    auto type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                                        VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT);
    if (!type) {
        type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
    if (!type) {
        return false;
    }
    auto allocation = vkInfo<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = *type;
    try {
        // Multisampling is optional. Leave the same managed headroom as
        // basemap work for authoritative chart coverage and fallback terrain.
        const auto priority = samples_ == VK_SAMPLE_COUNT_1_BIT ? currentJobPriority() : Priority::visibleBasemap;
        attachment.reservation = reserveGpu(options_, ResourceKind::gpuOther, requirements.size, priority);
    } catch (const GpuBudgetExceeded&) {
        return false;
    }
    if (!available(vkAllocateMemory(device_, &allocation, nullptr, &attachment.memory),
                   "Vulkan transient chart allocation")) {
        return false;
    }
    attachment.bytes = requirements.size;
    if (!available(vkBindImageMemory(device_, attachment.image, attachment.memory, 0),
                   "Vulkan transient chart memory binding")) {
        return false;
    }

    auto view = vkInfo<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = attachment.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {aspect, 0, 1, 0, 1};
    return available(vkCreateImageView(device_, &view, nullptr, &attachment.view),
                     "Vulkan transient chart image view creation");
}

void Renderer::Impl::destroyAttachment(AttachmentImage& attachment) {
    vkDestroyImageView(device_, attachment.view, nullptr);
    vkDestroyImage(device_, attachment.image, nullptr);
    vkFreeMemory(device_, attachment.memory, nullptr);
    attachment = {};
}

void Renderer::Impl::createImages() {
    const auto handles = enumerate<VkImage>([&](auto* count, auto* values) {
        return vkGetSwapchainImagesKHR(device_, swapchain_, count, values);
    }, "Vulkan swapchain image query");
    images_.resize(handles.size());
    for (std::size_t index = 0; index < handles.size(); ++index) {
        auto& entry = images_[index];
        entry.image = handles[index];
        auto view = vkInfo<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = entry.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = format_;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &view, nullptr, &entry.view), "Vulkan chart image view creation");
        const auto semaphore = vkInfo<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        // Reacquiring this image also retires the presentation queue's wait on its semaphore.
        check(vkCreateSemaphore(device_, &semaphore, nullptr, &entry.presentReady),
              "Vulkan present-ready semaphore creation");
    }
}

void Renderer::Impl::createFramebuffers() {
    const auto configuredSamples = samples_;
    const auto configuredDepth = depthFormat_;
    const auto useSingleSample = [&] {
        destroyAttachment(multisampleColor_);
        samples_ = VK_SAMPLE_COUNT_1_BIT;
        if (depthFormat_ != VK_FORMAT_UNDEFINED) depthFormat_ = depthFormat(samples_, extent_);
    };
    const auto attachDepth = [&] {
        if (createAttachment(depth_, depthFormat_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_DEPTH_BIT)) return true;
        destroyAttachment(depth_);
        return false;
    };
    if (samples_ != VK_SAMPLE_COUNT_1_BIT &&
        !createAttachment(multisampleColor_, format_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) {
        useSingleSample();
    }
    if (depthFormat_ != VK_FORMAT_UNDEFINED && !attachDepth()) {
        const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;
        if (multisampled) useSingleSample();
        if (!multisampled || depthFormat_ == VK_FORMAT_UNDEFINED || !attachDepth()) {
            depthFormat_ = VK_FORMAT_UNDEFINED;
            std::clog << "Vulkan relief depth attachment unavailable\n";
        }
    }
    if (depthFormat_ != configuredDepth) selectedView_.reset();
    if (samples_ != configuredSamples || depthFormat_ != configuredDepth) createPipeline(format_);
    for (auto& entry : images_) {
        const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;
        const bool hasDepth = depthFormat_ != VK_FORMAT_UNDEFINED;
        const std::array attachments{multisampled ? multisampleColor_.view : entry.view,
                                     multisampled ? entry.view : depth_.view, depth_.view};
        auto framebuffer = vkInfo<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        framebuffer.renderPass = renderPass_;
        framebuffer.attachmentCount = 1U + multisampled + hasDepth;
        framebuffer.pAttachments = attachments.data();
        framebuffer.width = extent_.width;
        framebuffer.height = extent_.height;
        framebuffer.layers = 1;
        check(vkCreateFramebuffer(device_, &framebuffer, nullptr, &entry.framebuffer),
              "Vulkan framebuffer creation");
    }
}

std::optional<std::uint32_t> Renderer::Impl::memoryType(std::uint32_t allowed,
                                                       VkMemoryPropertyFlags flags) const {
    for (std::uint32_t type = 0; type < memoryProperties_.memoryTypeCount; ++type) {
        if ((allowed & (1U << type)) && (memoryProperties_.memoryTypes[type].propertyFlags & flags) == flags) {
            return type;
        }
    }
    return std::nullopt;
}

void Renderer::Impl::createBuffer(Buffer& target, VkDeviceSize capacity, BufferPurpose purpose, Priority priority) const {
    Buffer buffer;
    buffer.device = device_;
    auto info = vkInfo<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    info.size = capacity;
    switch (purpose) {
    case BufferPurpose::geometry:
        info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        break;
    case BufferPurpose::overlay:
        info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        break;
    case BufferPurpose::terrainIndex:
        info.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        break;
    case BufferPurpose::upload:
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        break;
    case BufferPurpose::readback:
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        break;
    case BufferPurpose::uniform:
        info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        break;
    }
    checkGpuAllocation(vkCreateBuffer(device_, &info, nullptr, &buffer.buffer), "Vulkan chart buffer creation");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, buffer.buffer, &requirements);
    constexpr auto host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    std::optional<std::uint32_t> type;
    if (purpose == BufferPurpose::readback) {
        type = memoryType(requirements.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (!type) {
            type = memoryType(requirements.memoryTypeBits, host);
        }
    } else if (purpose == BufferPurpose::overlay || purpose == BufferPurpose::terrainIndex ||
               purpose == BufferPurpose::uniform) {
        type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | host);
        if (!type) type = memoryType(requirements.memoryTypeBits, host);
    } else if (purpose == BufferPurpose::upload) {
        type = memoryType(requirements.memoryTypeBits, host);
    } else {
        // Pi and other unified-memory GPUs can fill the final buffer without a transfer.
        if (deviceProperties_.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | host);
        }
        if (!type) {
            type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        }
    }
    if (!type) {
        throw std::runtime_error("No usable memory type for a Vulkan chart buffer");
    }
    auto allocate = vkInfo<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = *type;
    ResourceKind kind = ResourceKind::gpuOther;
    switch (purpose) {
    case BufferPurpose::geometry:
    case BufferPurpose::overlay:
    case BufferPurpose::terrainIndex: kind = ResourceKind::gpuGeometry; break;
    case BufferPurpose::upload:
    case BufferPurpose::readback: kind = ResourceKind::gpuStaging; break;
    case BufferPurpose::uniform: break;
    }
    buffer.reservation = reserveGpu(options_, kind, requirements.size, priority);
    checkGpuAllocation(vkAllocateMemory(device_, &allocate, nullptr, &buffer.memory), "Vulkan chart buffer memory allocation");
    checkGpuAllocation(vkBindBufferMemory(device_, buffer.buffer, buffer.memory, 0), "Vulkan chart buffer memory binding");
    const auto flags = memoryProperties_.memoryTypes[*type].propertyFlags;
    if ((flags & host) == host) {
        void* mapped{};
        checkGpuAllocation(vkMapMemory(device_, buffer.memory, 0, capacity, 0, &mapped), "Vulkan chart memory mapping");
        buffer.mapped = static_cast<std::byte*>(mapped);
    }
    buffer.capacity = capacity;
    target.swap(buffer);
}

std::unique_ptr<Texture> Renderer::Impl::createTexture(VkExtent2D extent, std::span<const std::uint8_t> rgba,
                                                       const SymbolAtlas* symbols, Priority priority) const {
    if (rgba.size() % 4 != 0 || rgba.size() / 4 != VkDeviceSize{extent.width} * extent.height) {
        throw std::invalid_argument("Invalid Vulkan chart texture pixels");
    }
    auto texture = createWritableTexture(extent, symbols, priority);
    std::memcpy(texture->staging.mapped, rgba.data(), rgba.size());
    return texture;
}

std::unique_ptr<Texture> Renderer::Impl::createWritableTexture(VkExtent2D extent, const SymbolAtlas* symbols,
                                                               Priority priority,
                                                               std::shared_ptr<TextureDescriptorPool> sharedPool,
                                                               std::optional<TerrainTileId> terrainId) const {
    std::optional<terrain_trace::Scope> allocation;
    if (terrainId) allocation.emplace("texture_allocation", terrainId);
    const auto limit = deviceProperties_.limits.maxImageDimension2D;
    if (extent.width == 0 || extent.height == 0 || extent.width > limit || extent.height > limit ||
        static_cast<std::size_t>(extent.width) > std::numeric_limits<std::size_t>::max() / 4 / extent.height) {
        throw std::invalid_argument("Invalid Vulkan chart texture dimensions or pixels");
    }
    auto texture = std::make_unique<Texture>(device_);
    texture->extent = extent;

    auto image = vkInfo<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = textureFormat;
    image.extent = {extent.width, extent.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    checkGpuAllocation(vkCreateImage(device_, &image, nullptr, &texture->image), "Vulkan chart texture creation");

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, texture->image, &requirements);
    const auto type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!type) {
        throw std::runtime_error("No usable memory type for a Vulkan chart texture");
    }
    auto allocate = vkInfo<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = *type;
    {
        std::optional<terrain_trace::Scope> reservation;
        if (terrainId) reservation.emplace("gpu_resource_reservation", terrainId);
        texture->reservation = reserveGpu(options_, ResourceKind::gpuTexture, requirements.size, priority);
    }
    checkGpuAllocation(vkAllocateMemory(device_, &allocate, nullptr, &texture->memory), "Vulkan chart texture memory allocation");
    checkGpuAllocation(vkBindImageMemory(device_, texture->image, texture->memory, 0), "Vulkan chart texture memory binding");

    auto view = vkInfo<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = texture->image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = textureFormat;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    checkGpuAllocation(vkCreateImageView(device_, &view, nullptr, &texture->view), "Vulkan chart texture view creation");

    const std::array poolSizes{VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
                               VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
    texture->sharedDescriptors = std::move(sharedPool);
    if (!texture->sharedDescriptors) {
        auto pool = vkInfo<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pool.maxSets = 1;
        pool.poolSizeCount = symbols ? 2U : 1U;
        pool.pPoolSizes = poolSizes.data();
        checkGpuAllocation(vkCreateDescriptorPool(device_, &pool, nullptr, &texture->descriptors),
                           "Vulkan chart texture descriptor pool creation");
    }
    auto set = vkInfo<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    set.descriptorPool = texture->sharedDescriptors ? texture->sharedDescriptors->handle : texture->descriptors;
    set.descriptorSetCount = 1;
    set.pSetLayouts = symbols ? &symbolDescriptors_ : &textureDescriptors_;
    const auto allocated = vkAllocateDescriptorSets(device_, &set, &texture->descriptor);
    if (allocated == VK_ERROR_OUT_OF_POOL_MEMORY || allocated == VK_ERROR_FRAGMENTED_POOL) {
        throw GpuBudgetExceeded("Vulkan chart texture descriptor allocation");
    }
    checkGpuAllocation(allocated, "Vulkan chart texture descriptor allocation");
    const VkDescriptorImageInfo descriptor{textureSampler_, texture->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    std::array<VkWriteDescriptorSet, 2> writes{};
    writes[0] = vkInfo<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    writes[0].dstSet = texture->descriptor;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &descriptor;
    VkDescriptorBufferInfo palette{};
    if (symbols) {
        // chart.vert reads the token colors as uvec4 tokens[64].
        std::array<std::uint32_t, paletteTokenCount> colors{};
        for (std::uint32_t index = 0; index < colors.size(); ++index) {
            colors[index] = index < symbols->palette.size() ? symbols->palette[index] : paletteToken(index);
        }
        colors[worldCoastlinePaletteIndex] = worldCoastlineColor(symbols->background);
        createBuffer(texture->palette, sizeof(colors), BufferPurpose::uniform, priority);
        if (!texture->palette.mapped) throw std::runtime_error("No host-visible memory for the Vulkan palette");
        std::memcpy(texture->palette.mapped, colors.data(), sizeof(colors));
        palette = {texture->palette.buffer, 0, sizeof(colors)};
        writes[1] = vkInfo<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[1].dstSet = texture->descriptor;
        writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[1].pBufferInfo = &palette;
    }
    {
        std::optional<terrain_trace::Scope> descriptorUpdate;
        if (terrainId) descriptorUpdate.emplace("gpu_descriptor_update", terrainId);
        vkUpdateDescriptorSets(device_, symbols ? 2U : 1U, writes.data(), 0, nullptr);
    }

    allocation.reset();
    std::optional<terrain_trace::Scope> staging;
    if (terrainId) staging.emplace("staging_allocation", terrainId);
    createBuffer(texture->staging, VkDeviceSize{extent.width} * extent.height * 4, BufferPurpose::upload, priority);
    return texture;
}

void Renderer::Impl::setRaster(const Raster& raster) {
    if (!raster.bounds.valid() || raster.bounds.west == raster.bounds.east ||
        raster.bounds.south == raster.bounds.north) {
        throw std::invalid_argument("Invalid NOAA raster bounds");
    }
    std::unique_ptr<Texture> texture;
    try {
        texture = createTexture({raster.width, raster.height}, raster.rgba);
        texture->pickAlpha = makePickAlpha(texture->extent, raster.rgba, options_, ResourceKind::overlayRaster);
    } catch (const GpuBudgetExceeded& error) {
        std::clog << "Chart raster upload deferred. " << error.what() << '\n';
        return;
    }
    texture->bounds = raster.bounds;
    if (renderPass_ && !rasterPipeline_) {
        createDrawPipeline(format_, DrawPass::raster, rasterPipeline_);
    }
    pendingRaster_ = std::move(texture);
}

void Renderer::Impl::clearRaster() {
    pendingRaster_.reset();
    if (activeRaster_) {
        retiredTextures_.push_back(std::move(activeRaster_));
    }
    releaseCompletedTextures();
}

OverlayBatchResult Renderer::Impl::applyOverlayBatch(OverlayBatch batch) {
    if (batch.upsert.empty() && batch.remove.empty()) return {};
    const auto started = Clock::now();
    const auto limit = deviceProperties_.limits.maxImageDimension2D;
    for (const auto& overlay : batch.upsert) {
        const auto* raster = std::get_if<OverlayRaster>(&overlay.geometry);
        if (raster && raster->image && (raster->image->width > limit || raster->image->height > limit)) {
            throw std::invalid_argument("Overlay image exceeds the Vulkan device image size");
        }
    }
    auto report = overlays_.apply(std::move(batch));
    overlayView_.reset();
    retireUnusedOverlayTextures();
    geometryActivity_.overlayUpdateMilliseconds += millis(Clock::now() - started);
    return report;
}

void Renderer::Impl::retireUnusedOverlayTextures() {
    for (auto it = overlayTextures_.begin(); it != overlayTextures_.end();) {
        if (!it->second->overlaySource.expired() && overlays_.containsImage(it->first)) {
            ++it;
        } else {
            retiredTextures_.push_back(std::move(it->second));
            it = overlayTextures_.erase(it);
        }
    }
}

void Renderer::Impl::setTerrainTiles(std::vector<std::shared_ptr<const HeightTile>> tiles, std::optional<bool> hierarchyPending) {
    terrainHierarchyPending_ = hierarchyPending;
    decltype(wantedTerrain_) requested;
    for (auto& tile : tiles) {
        if (tile && validTerrainTileId(tile->id) && completeTerrainTile(*tile)) {
            const auto id = tile->id;
            requested.insert_or_assign(id, std::move(tile));
        }
    }
    if (requested == wantedTerrain_) return;
    if (wantedTerrain_.empty() != requested.empty()) selectedView_.reset();
    wantedTerrain_ = std::move(requested);
    terrainCoverageDirty_ = true;
}

bool Renderer::Impl::updateOverlayTerrain(View view) {
    const terrain_trace::Scope preparation("terrain_overlay_surface");
    std::vector<OverlayTerrainPatch> next;
    if (!visibleTerrain_.empty() && !shadesChart(view) && view.tilt > 0.0 && view.relief.opacity > 0.0F &&
        (view.relief.showLand || view.relief.showWater) && overlays_.hasTerrainOverlays()) {
        next.reserve(visibleTerrain_.size());
        for (const auto& draw : visibleTerrain_) {
            auto tile = draw.geometry->source.lock();
            auto parent = draw.parent->source.lock();
            if (!tile || !parent) continue;
            next.push_back({std::move(tile), std::move(parent),
                            draw.geometry->previous ? draw.geometry->previous->source : nullptr,
                            draw.parent->previous ? draw.parent->previous->source : nullptr,
                            draw.startupBlend ? terrain_.at(TerrainTileId{}).source.lock() : nullptr,
                            draw.quadrant, draw.edgeModes, draw.edgeAdmissions, draw.cornerAdmissions,
                            draw.pinnedCorners, draw.replacementPhase, draw.admissionMorph, draw.shift});
        }
    }
    if (next == overlayTerrain_) return false;
    overlayTerrain_ = std::move(next);
    ++overlayTerrainRevision_;
    overlayView_.reset();
    return true;
}

void Renderer::Impl::projectOverlays(View view, int width, int height, Point drawable) {
    const Point logical{static_cast<double>(width), static_cast<double>(height)};
    if (overlayView_ == view && overlaySize_ == logical && overlayDrawable_ == drawable &&
        !overlays_.projectionPending()) return;
    const terrain_trace::Scope projectionScope("overlay_projection");
    const auto started = Clock::now();
    const ChartCoordinates coordinates(view, logical, drawable);
    overlayObstacles_.clear();
    for (const auto box : layoutObstacles_) {
        overlayObstacles_.push_back({box.west + width * 0.5, height * 0.5 - box.north,
                                     box.east + width * 0.5, height * 0.5 - box.south});
    }
    OverlayScene::TerrainProjector terrain;
    if (!overlayTerrain_.empty() && showsRelief(view, width, height) && !shadesChart(view) && view.relief.opacity > 0.0F) {
        const ReliefProjection projection(view, height);
        const auto eye = terrainLodCamera(view);
        const bool protectChart = protectsNauticalCoverage(view);
        terrain = [this, view, &coordinates, projection, eye, protectChart](Point projected) {
            auto pixel = coordinates.screenAtProjected(projected);
            if (protectChart && std::ranges::any_of(active_, [&](const auto* entry) {
                    const auto& chart = *entry->chart;
                    if (chart.rasterPage) return false;
                    const auto point = nearestWorldCopy(projected, chart.bounds.center().x);
                    return chart.bounds.intersects({point.x, point.y, point.x, point.y}) &&
                        coverageContains(chart, projected);
                })) return pixel;

            for (const auto& patch : overlayTerrain_) {
                if (const auto height = sampleOverlayTerrain(patch, projected, projection, eye, view.relief)) {
                    pixel.y -= *height * projection.sine / view.metersPerPixel;
                    break;
                }
            }
            return pixel;
        };
    }
    overlays_.project(coordinates, view, logical, overlayObstacles_, overlayTerrainRevision_, terrain);
    // DPI-only changes can replace generated UI masks without an overlay batch.
    // Retire the superseded textures through the normal in-flight frame fence.
    retireUnusedOverlayTextures();
    geometryActivity_.overlayProjectionMilliseconds += millis(Clock::now() - started);
    geometryActivity_.overlayRebuiltMeshes = overlays_.rebuiltMeshes();
    geometryActivity_.overlayRebuiltVertices = overlays_.rebuiltVertices();
    overlayView_ = view;
    overlaySize_ = logical;
    overlayDrawable_ = drawable;
    ++overlayGeneration_;

    overlayObstacles_.assign(layoutObstacles_.begin(), layoutObstacles_.end());
    for (const auto box : overlays_.reservations()) {
        overlayObstacles_.push_back({box.west - width * 0.5, height * 0.5 - box.north,
                                     box.east - width * 0.5, height * 0.5 - box.south});
    }
    if (!std::ranges::equal(chartLayoutObstacles_, overlayObstacles_, [](Bounds a, Bounds b) {
            return a.west == b.west && a.south == b.south && a.east == b.east && a.north == b.north;
        })) {
        chartLayoutObstacles_.swap(overlayObstacles_);
        selectedView_.reset();
    }
}

void Renderer::Impl::prepareOverlays(Frame& frame) {
    limitedOverlays_.assign(overlays_.resourceLimited().begin(), overlays_.resourceLimited().end());
    const auto draws = overlays_.draws();
    if (draws.empty()) {
        if (overlays_.vertexCapacity() == 0) {
            frame.overlayVertices.reset();
            frame.overlayMeshRevisions.clear();
            frame.packedOverlayOffsets.clear();
        }
        return;
    }
    const auto bytes = static_cast<VkDeviceSize>(overlays_.vertexCapacity()) * sizeof(Vertex);
    const auto allocate = [&](VkDeviceSize capacity, Priority priority = Priority::visibleChart) {
        for (;;) {
            try {
                createBuffer(frame.overlayVertices, capacity, BufferPurpose::overlay, priority);
                frame.overlayMeshRevisions.clear();
                return true;
            } catch (const GpuBudgetExceeded&) {
                if (priority != Priority::criticalOverlay || !reclaimBasemapGeometry()) return false;
            }
        }
    };
    if (frame.overlayVertices.capacity < bytes) {
        constexpr VkDeviceSize chunk = 64 * 1024;
        allocate(((bytes - 1) / chunk + 1) * chunk);
    }
    const auto wasPacked = std::exchange(frame.packedOverlays, frame.overlayVertices.capacity < bytes);
    if (wasPacked || frame.packedOverlays) frame.overlayMeshRevisions.clear();
    if (frame.packedOverlays) {
        // Under pressure, use the space available in this frame for essential
        // overlays first. Keep the independent paint order when recording.
        VkDeviceSize criticalBytes{}, visibleBytes{};
        for (const auto& draw : draws) {
            visibleBytes += draw.vertices.size_bytes();
            if (draw.safetyCritical) criticalBytes += draw.vertices.size_bytes();
        }
        const auto previous = frame.overlayVertices.capacity;
        if (previous < visibleBytes && !allocate(visibleBytes)) {
            // The frame fence has completed. Its old allocation is safe to
            // release, and must not block admission for the replacement.
            frame.overlayVertices.reset();
            if (!allocate(visibleBytes) &&
                !(criticalBytes && allocate(std::max(criticalBytes, previous), Priority::criticalOverlay)) &&
                !(criticalBytes && allocate(criticalBytes, Priority::criticalOverlay)) && previous) {
                allocate(previous, Priority::criticalOverlay);
            }
        }
        frame.packedOverlayOffsets.clear();
        std::uint32_t used{};
        for (const bool critical : {true, false}) {
            for (const auto& draw : draws) {
                if (draw.safetyCritical != critical) continue;
                if ((static_cast<VkDeviceSize>(used) + draw.vertexCount) * sizeof(Vertex) >
                    frame.overlayVertices.capacity) continue;
                frame.packedOverlayOffsets.emplace(draw.id, used);
                used += draw.vertexCount;
            }
        }
    }
    const SymbolAtlas unusedPalette;
    std::uint64_t written{};
    // Admit safety-critical raster textures first. Their paint order remains unchanged.
    for (auto it = draws.rbegin(); it != draws.rend(); ++it) {
        const auto& draw = *it;
        const auto start = overlayVertexStart(frame, draw);
        if (!start) {
            limitedOverlays_.push_back(draw.id);
            continue;
        }
        const auto offset = static_cast<VkDeviceSize>(*start) * sizeof(Vertex);
        auto& revision = frame.overlayMeshRevisions[*start];
        if (revision != draw.meshRevision) {
            std::memcpy(static_cast<std::byte*>(frame.overlayVertices.mapped) + offset,
                        draw.vertices.data(), draw.vertices.size_bytes());
            written += draw.vertices.size_bytes();
            revision = draw.meshRevision;
        }
        if (!draw.image || overlayTextures_.contains(draw.image.get())) continue;
        const auto& image = *draw.image;
        for (unsigned attempt = 0;; ++attempt) {
            try {
                const auto priority = draw.safetyCritical ? Priority::criticalOverlay : Priority::visibleChart;
                auto texture = createTexture({image.width, image.height}, image.rgba, &unusedPalette, priority);
                texture->overlaySource = draw.image;
                overlayTextures_.emplace(draw.image.get(), std::move(texture));
                break;
            } catch (const GpuBudgetExceeded&) {
                // A DPI replacement may fit by itself but not alongside the
                // previous texture. Reclaim completed work first, then wait
                // only an older submitted frame if its retirement is blocking
                // admission. Normal frames never take this extra fence wait.
                if (attempt == 0) {
                    releaseCompletedTextures();
                    continue;
                }
                if (attempt == 1 && waitForRetiredTextures()) continue;
                if (draw.safetyCritical && reclaimBasemapGeometry()) continue;
                limitedOverlays_.push_back(draw.id);
                break;
            }
        }
    }
    if (written) {
        ++geometryActivity_.overlayUploads;
        geometryActivity_.overlayVertexUploadBytes += written;
    }
    frame.overlayGeneration = overlayGeneration_;
}

void Renderer::Impl::uploadOverlayImages(const Frame& frame) {
    if (frame.overlayGeneration != overlayGeneration_) return;
    for (const auto& draw : overlays_.draws()) {
        if (!draw.image || !overlayVertexStart(frame, draw)) continue;
        const auto found = overlayTextures_.find(draw.image.get());
        if (found == overlayTextures_.end()) continue;
        auto& texture = *found->second;
        if (texture.uploadSerial == 0) {
            uploadTexture(frame.commands, texture);
            geometryActivity_.overlayImageUploadBytes += draw.image->rgba.size();
        }
        texture.lastUse = serial_;
    }
}

void Renderer::Impl::retireTerrainTexture(std::unique_ptr<Texture> texture) {
    if (texture->lastUse > completedSerial_) retiredTextures_.push_back(std::move(texture));
}

bool Renderer::Impl::reclaimTerrain(TerrainReclaim scope) {
    auto oldest = terrain_.end();
    for (auto item = terrain_.begin(); item != terrain_.end(); ++item) {
        if ((item->first.zoom == 0 && scope != TerrainReclaim::fallback) ||
            (scope == TerrainReclaim::inactive &&
             (wantedTerrain_.contains(item->first) || terrainStartupTiles_.contains(item->first))) ||
            item->second.texture->lastUse > completedSerial_) continue;
        // The map visits the root first. Reclaim finer tiles before removing
        // the last available terrain surface to make room for a chart.
        if (oldest == terrain_.end() || oldest->first.zoom == 0 ||
            item->second.texture->lastUse < oldest->second.texture->lastUse) oldest = item;
    }
    if (oldest == terrain_.end()) {
        if (scope != TerrainReclaim::fallback || !terrain_.empty() || !terrainIndices_.buffer ||
            terrainIndicesLastUse_ > completedSerial_) {
            return false;
        }
        terrainIndices_.reset();
        terrainIndicesLastUse_ = 0;
        return true;
    }
    if (oldest->second.previous) retireTerrainTexture(std::move(oldest->second.previous->texture));
    terrain_.erase(oldest);
    terrainCoverageDirty_ = true;
    if (options_.resources) options_.resources->recordEvictions(1);
    return true;
}

std::optional<std::uint64_t> Renderer::Impl::pendingTerrainFence() const {
    std::optional<std::uint64_t> pending;
    if (terrainIndicesLastUse_ > completedSerial_) pending = terrainIndicesLastUse_;
    const auto observe = [&](const Texture& texture) {
        if (texture.lastUse > completedSerial_) pending = std::min(pending.value_or(texture.lastUse), texture.lastUse);
    };
    for (const auto& [id, geometry] : terrain_) {
        observe(*geometry.texture);
        if (geometry.previous) observe(*geometry.previous->texture);
    }
    return pending;
}

void Renderer::Impl::buildTerrainCoverage(View view, int height, Bounds viewport, Clock::time_point now) {
    const terrain_trace::Scope admission("terrain_admission_selection");
    terrainCoverageDirty_ = false;
    terrainCoverageViewport_ = viewport;
    std::set<TerrainTileId> blocked;
    using Coverage = std::map<TerrainTileId, std::size_t>;
    const ReliefProjection projection(view, height);
    const bool blending = terrainStartup_ == TerrainStartup::blending && terrainStartupPhase_ != 0;
    const bool coarseOnly = terrainStartup_ == TerrainStartup::staging ||
        (terrainStartup_ == TerrainStartup::blending && !blending);
    const auto wanted = [&](TerrainTileId id) {
        if (blending) return terrainStartupTiles_.contains(id);
        return !coarseOnly && wantedTerrain_.contains(id);
    };

    // A draw region can use a whole tile or one of its quadrants. The region
    // index records both spatial coverage and the resolution of the actual grid.
    const auto assemble = [&](auto&& traverse, TerrainTileId id, Coverage& levels) -> void {
        const auto found = terrain_.find(id);
        if (found == terrain_.end() || blocked.contains(id) || (id.zoom && !wanted(id))) return;
        auto& geometry = found->second;
        auto* parent = id.zoom ? &terrain_.at(terrainParent(id)) : &geometry;
        const auto add = [&](int quadrant) {
            const TerrainDraw draw{id, &geometry, parent, quadrant};
            levels.emplace(terrainRegion(draw), terrainCoverage_.size());
            terrainCoverage_.push_back(draw);
        };
        std::array<bool, 4> children{};
        if (id.zoom < maximumTerrainZoom) {
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                const auto child = terrainChild(id, quadrant);
                children[quadrant] = wanted(child) && terrain_.contains(child) && !blocked.contains(child);
            }
        }
        // Skip an intermediate animation if a prepared child can use it
        // and the finer surface is already equivalent inside this viewport.
        // A visibly changed intermediate still admits against its parent.
        const bool preparedChild = std::ranges::any_of(children, std::identity{});
        if (!blending && id.zoom && preparedChild && !geometry.previous && !parent->previous &&
            (!geometry.exposed || now - *geometry.exposed < terrainRefinementDuration)) {
            const auto source = geometry.source.lock();
            const auto coarse = parent->source.lock();
            const auto drawableMetresPerPixel = view.metersPerPixel * height / extent_.height;
            if (source && coarse && visuallyEquivalentTerrain(*source, *coarse, viewport, projection,
                                                               drawableMetresPerPixel)) {
                geometry.exposed = now - terrainRefinementDuration;
                terrain_trace::instant("tile_admission_equivalent", id, static_cast<std::int64_t>(serial_));
            }
        }
        const bool exposed = blending || !id.zoom || (geometry.exposed && now - *geometry.exposed >= terrainRefinementDuration);
        if (!preparedChild || !exposed) {
            add(wholeTerrainTile);
            return;
        }
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            if (children[quadrant]) traverse(traverse, terrainChild(id, quadrant), levels);
            else add(quadrant);
        }
    };
    const auto visitNeighbors = [](const Coverage& levels, TerrainTileId region, std::size_t side, auto action) {
        constexpr std::array offsets{std::array{0, -1}, std::array{1, 0}, std::array{0, 1}, std::array{-1, 0}};
        constexpr std::array boundaryChildren{std::array{2, 3}, std::array{0, 2}, std::array{0, 1}, std::array{1, 3}};
        const int count = 1 << region.zoom;
        region.x = (region.x + offsets[side][0] + count) % count;
        region.y += offsets[side][1];
        if (region.y < 0 || region.y >= count) return;
        for (auto ancestor = region; ancestor.zoom >= 0; ancestor = terrainParent(ancestor)) {
            if (const auto hit = levels.find(ancestor); hit != levels.end()) {
                action(hit->second);
                return;
            }
        }
        // An adjacent region can contain both finer children and unrefined
        // quadrants. Visit only the descendants along our shared edge.
        const auto descend = [&](auto&& visit, TerrainTileId id) -> void {
            if (const auto hit = levels.find(id); hit != levels.end()) {
                action(hit->second);
            } else if (id.zoom < maximumTerrainZoom) {
                for (int quadrant : boundaryChildren[side]) visit(visit, terrainChild(id, quadrant));
            }
        };
        descend(descend, region);
    };
    const auto edgeMayAppear = [&](TerrainTileId region, std::size_t side) {
        auto edge = terrainTileBounds(region);
        switch (side) {
        case 0: edge.south = edge.north; break;
        case 1: edge.west = edge.east; break;
        case 2: edge.north = edge.south; break;
        default: edge.east = edge.west; break;
        }
        const auto shift = std::round((viewport.center().x - edge.center().x) / worldWidth) * worldWidth;
        edge.west += shift;
        edge.east += shift;
        return edge.intersects(viewport);
    };
    const auto compatible = [](const TerrainDraw& draw, const TerrainDraw& other, std::size_t side) {
        // Fine boundary vertices collapse to their parent's lattice. If
        // either source generation disagrees on that shared strip, retain
        // the coarser cut until the ordinary admission can coordinate it.
        if (draw.id.zoom < other.id.zoom || draw.id.zoom > other.id.zoom + 1) return true;
        const auto lhs = draw.id.zoom == other.id.zoom ? draw.geometry->source.lock() : draw.parent->source.lock();
        const auto rhs = other.geometry->source.lock();
        if (!lhs || !rhs) return false;
        if (lhs->id == rhs->id) return true;
        constexpr std::array offsets{std::array{0, -1}, std::array{1, 0}, std::array{0, 1}, std::array{-1, 0}};
        const auto [dx, dy] = offsets[side];
        const int columns = 1 << lhs->id.zoom;
        if (rhs->id.x != (lhs->id.x + dx + columns) % columns || rhs->id.y != lhs->id.y + dy) return false;
        return terrainBoundaryMatches(*lhs, *rhs, dx, dy);
    };

    Coverage levels;
    for (;;) {
        terrainCoverage_.clear();
        levels.clear();
        assemble(assemble, {}, levels);
        bool balanced = true;
        for (const auto& draw : terrainCoverage_) {
            const auto region = terrainRegion(draw);
            for (std::size_t side = 0; side < 4; ++side) {
                if (!edgeMayAppear(region, side)) continue;
                visitNeighbors(levels, region, side, [&](std::size_t adjacent) {
                    const auto& other = terrainCoverage_[adjacent];
                    const int neighbor = other.id.zoom;
                    if (blending && draw.id.zoom > 0 && !compatible(draw, other, side)) {
                        if (blocked.insert(draw.id).second) balanced = false;
                        if (draw.id.zoom == neighbor && blocked.insert(other.id).second) balanced = false;
                    }
                    if (draw.id.zoom <= neighbor + 1) return;
                    // Hold deeper leaves until a visible coarse neighbor
                    // can refine. Offscreen edges cannot constrain the view.
                    auto child = draw.id;
                    while (child.zoom > neighbor + 2) child = terrainParent(child);
                    if (blocked.insert(child).second) balanced = false;
                });
            }
        }
        std::map<std::pair<int, int>, int> cornerLods;
        for (const auto& draw : terrainCoverage_) {
            for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
                const auto [item, inserted] = cornerLods.try_emplace(terrainCornerKey(draw, corner), draw.id.zoom);
                if (!inserted) item->second = std::min(item->second, draw.id.zoom);
            }
        }
        for (const auto& draw : terrainCoverage_) {
            const auto grid = terrainGridBounds(draw.quadrant);
            for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
                const int coarsest = cornerLods.at(terrainCornerKey(draw, corner));
                if (draw.id.zoom <= coarsest + 1) continue;
                const auto& axes = terrainCornerAxes[corner];
                auto position = terrainTileSample(draw.id, grid[axes[0]], grid[axes[1]]);
                position.x += std::round((viewport.center().x - position.x) / worldWidth) * worldWidth;
                if (!viewport.intersects({position.x, position.y, position.x, position.y})) continue;
                // Diagonally adjacent regions also need a common coarse
                // sample. Hold the deeper branch by the same 2:1 rule.
                auto child = draw.id;
                while (child.zoom > coarsest + 2) child = terrainParent(child);
                if (blocked.insert(child).second) balanced = false;
            }
        }
        if (balanced) break;
    }

    // Link equal-resolution edges so their admission replaces old coverage
    // at the same rate. A pinned segment also pins equal-resolution edges
    // that overlap it. Mixed resolutions use the actual coarse lattice.
    const terrain_trace::Scope topology("terrain_neighbor_topology");
    const std::size_t edgeCount = 4 * terrainCoverage_.size();
    std::vector<std::size_t> groups(edgeCount);
    std::iota(groups.begin(), groups.end(), 0);
    std::vector<TerrainEdge> modes(edgeCount);
    const auto group = [&](std::size_t edge) {
        while (groups[edge] != edge) {
            groups[edge] = groups[groups[edge]];
            edge = groups[edge];
        }
        return edge;
    };
    for (std::size_t i = 0; i < terrainCoverage_.size(); ++i) {
        auto& draw = terrainCoverage_[i];
        const auto region = terrainRegion(draw);
        const auto grid = terrainGridBounds(draw.quadrant);
        for (std::size_t side = 0; side < 4; ++side) {
            const auto edge = 4 * i + side;
            visitNeighbors(levels, region, side, [&](std::size_t adjacent) {
                const auto neighboringLevel = terrainCoverage_[adjacent].id.zoom;
                if (draw.id.zoom == neighboringLevel) {
                    groups[group(edge)] = group(4 * adjacent + (side + 2) % 4);
                    const auto& neighbor = terrainCoverage_[adjacent];
                    const auto neighborGrid = terrainGridBounds(neighbor.quadrant);
                    // A corner can meet the middle of an uninterrupted
                    // same-resolution edge. Lock it to that edge's phase.
                    const auto axis = side % 2;
                    const int offset = (axis == 0 ? draw.id.x : draw.id.y) * HeightTile::intervals;
                    const int nearby = (axis == 0 ? neighbor.id.x : neighbor.id.y) * HeightTile::intervals;
                    for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
                        const auto& sides = terrainCornerSides[corner];
                        if (sides[0] != static_cast<int>(side) && sides[1] != static_cast<int>(side)) continue;
                        const auto along = offset + grid[terrainCornerAxes[corner][axis]];
                        if (along > nearby + neighborGrid[axis] && along < nearby + neighborGrid[axis + 2]) {
                            draw.cornerLocks[corner] = static_cast<int>(side);
                        }
                    }
                } else if (draw.id.zoom == neighboringLevel + 1) {
                    modes[edge] = TerrainEdge::collapse;
                } else if (draw.id.zoom + 1 == neighboringLevel) {
                    modes[edge] = TerrainEdge::pin;
                }
            });
        }
    }
    for (std::size_t edge = 0; edge < edgeCount; ++edge) {
        auto& shared = modes[group(edge)];
        shared = std::max(shared, modes[edge]);
    }
    for (std::size_t i = 0; i < terrainCoverage_.size(); ++i) {
        auto& draw = terrainCoverage_[i];
        for (std::size_t side = 0; side < 4; ++side) {
            const auto edge = group(4 * i + side);
            draw.edgeGroups[side] = edge;
            draw.edgeModes |= static_cast<std::uint32_t>(modes[edge]) << (2 * side);
        }
    }
    std::map<std::pair<int, int>, std::size_t> corners;
    for (auto& draw : terrainCoverage_) {
        for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
            draw.cornerGroups[corner] = corners.try_emplace(terrainCornerKey(draw, corner), corners.size()).first->second;
        }
    }
    terrainCornerGroupCount_ = corners.size();
}

bool Renderer::Impl::terrainHierarchyMayAdvance() const {
    return terrainStartup_ == TerrainStartup::staging && terrainStartupTime_ &&
        ((!terrainHierarchyPending_.value_or(false) && !terrainUploadPending_) ||
         Clock::now() - *terrainStartupTime_ >= terrainStartupStagingDuration);
}

void Renderer::Impl::finishTerrainStartup(Clock::time_point now) {
    for (const auto id : terrainStartupPresented_) {
        const auto resident = terrain_.find(id);
        if (resident != terrain_.end()) resident->second.exposed = now - terrainRefinementDuration;
    }
    terrainStartupPresented_.clear();
    terrainStartupTiles_.clear();
    terrainStartupTime_.reset();
    terrainStartup_ = TerrainStartup::complete;
    terrainCoverageDirty_ = true;
}

void Renderer::Impl::advanceTerrainStartup(Clock::time_point now, Bounds viewport, bool canAdmitLateHierarchy) {
    if (terrainStartup_ == TerrainStartup::awaitingRoot && terrain_.contains(TerrainTileId{})) {
        const bool hasHierarchy = terrainHierarchyPending_ && wantedTerrain_.rbegin()->first.zoom >= 2;
        terrainStartup_ = terrainHierarchyPending_.value_or(false) || hasHierarchy ?
            TerrainStartup::staging : TerrainStartup::complete;
    }
    if (!terrain_.contains(TerrainTileId{})) return;

    // A new batch may arrive after staging timed out, or after navigation
    // returned to a coarse-only cut. Reuse the coordinated transition when
    // the last presentation had no other surface to preserve and a visible
    // child and grandchild are both ready to replace the root.
    const bool late = terrainStartup_ == TerrainStartup::complete && canAdmitLateHierarchy &&
        presentedTerrainRootOnly_ && std::ranges::any_of(terrain_, [&](const auto& item) {
            const auto id = item.first;
            if (id.zoom != 2 || !wantedTerrain_.contains(id)) return false;
            const auto parent = terrainParent(id);
            return wantedTerrain_.contains(parent) && terrain_.contains(parent) && terrainIntersectsViewport(id, viewport);
        });
    if (!late && !terrainHierarchyMayAdvance()) return;

    // Freeze the prepared cut for this short transition. Later arrivals
    // remain queued while the cut morphs from the already presented root.
    int deepest = 0;
    for (const auto& [id, geometry] : terrain_) {
        if (wantedTerrain_.contains(id)) {
            if (auto source = geometry.source.lock()) terrainStartupTiles_.try_emplace(id, std::move(source));
            deepest = std::max(deepest, id.zoom);
        }
    }
    if (deepest < 2) {
        finishTerrainStartup(now);
    } else {
        terrainStartup_ = TerrainStartup::blending;
        terrainStartupTime_ = now;
        terrainStartupPhase_ = 0;
        terrainStartupPresentedPhase_ = 0;
        terrainCoverageDirty_ = true;
        terrain_trace::instant(late ? "late_hierarchy_morph_started" : "startup_hierarchy_morph_started", {}, deepest);
    }
}

std::unique_ptr<Texture> Renderer::Impl::createTerrainTexture(const HeightTile& tile) {
    const auto priority = tile.id.zoom == 0 ? Priority::coarseTerrain : Priority::shownRelief;
    if (!terrainDescriptors_) {
        // The fixed upper bound includes current, transitioning, and
        // fence-retired sets. Allocation and freeing stay on the render thread.
        constexpr std::uint32_t capacity = 1536;
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity};
        auto pool = vkInfo<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pool.maxSets = capacity;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        auto descriptors = std::make_shared<TextureDescriptorPool>(device_);
        checkGpuAllocation(vkCreateDescriptorPool(device_, &pool, nullptr, &descriptors->handle),
                           "Vulkan terrain descriptor pool creation");
        terrainDescriptors_ = std::move(descriptors);
    }
    auto texture = createWritableTexture({HeightTile::side, HeightTile::side}, nullptr, priority, terrainDescriptors_, tile.id);
    if (!terrainIndices_.buffer) {
        auto indices = std::array<std::uint16_t, (terrainIndicesPerQuadrant + parentIndicesPerQuadrant) * 4>{};
        auto next = indices.begin();
        constexpr auto side = HeightTile::intervals + 1;
        for (const int stride : {1, 2}) {
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                const auto [x0, y0, x1, y1] = terrainGridBounds(quadrant);
                for (int y = y0; y < y1; y += stride) {
                    for (int x = x0; x < x1; x += stride) {
                        const auto nw = y * side + x;
                        const auto ne = nw + stride;
                        const auto sw = nw + stride * side;
                        for (int vertex : {nw, ne, sw, ne, sw + stride, sw}) {
                            *next++ = static_cast<std::uint16_t>(vertex);
                        }
                    }
                }
            }
        }
        createBuffer(terrainIndices_, sizeof(indices), BufferPurpose::terrainIndex, Priority::coarseTerrain);
        std::memcpy(terrainIndices_.mapped, indices.data(), sizeof(indices));
    }
    auto* next = texture->staging.mapped;
    const auto packSample = [&next](std::int16_t elevation, TerrainSurface surface) {
        const auto code = static_cast<std::uint16_t>(static_cast<int>(elevation) + 32768);
        *next++ = static_cast<std::byte>(code & 255);
        *next++ = static_cast<std::byte>(code >> 8);
        *next++ = static_cast<std::byte>(surface);
        *next++ = std::byte{255};
    };
    for (std::size_t i = 0; i < tile.elevations.size(); ++i) {
        packSample(tile.elevations[i], tile.classification[i]);
    }
    return texture;
}

std::vector<TerrainTileId> Renderer::Impl::terrainReplacementBatch(std::size_t uploadLimit) const {
    struct Candidate {
        std::vector<TerrainTileId> neighbors;
        bool blocked{};
    };
    std::map<TerrainTileId, Candidate> candidates;
    for (const auto& [id, tile] : wantedTerrain_) {
        const auto resident = terrain_.find(id);
        if (resident == terrain_.end() || resident->second.lastDraw == 0 ||
            resident->second.lastDraw != lastTerrainDraw_) continue;
        const auto previous = resident->second.source.lock();
        if (!previous || previous == tile || (previous->elevations == tile->elevations &&
            previous->classification == tile->classification)) continue;
        candidates.try_emplace(id);
    }
    for (auto& [id, candidate] : candidates) {
        if (!id.zoom) continue;
        const auto& tile = *wantedTerrain_.at(id);
        const auto previous = terrain_.at(id).source.lock();
        if (!previous) {
            candidate.blocked = true;
            continue;
        }
        const int count = 1 << id.zoom;
        for (int dy : {-1, 0, 1}) {
            for (int dx : {-1, 0, 1}) {
                if ((!dx && !dy) || id.y + dy < 0 || id.y + dy >= count) continue;
                const TerrainTileId other{id.zoom, (id.x + dx + count) % count, id.y + dy};
                const auto neighbor = terrain_.find(other);
                const auto next = wantedTerrain_.find(other);
                if (neighbor == terrain_.end() || next == wantedTerrain_.end() ||
                    neighbor->second.lastDraw != lastTerrainDraw_) continue;
                const auto oldNeighbor = neighbor->second.source.lock();
                if (!oldNeighbor || terrainBoundaryMatches(tile, *previous, dx, dy, true) ||
                    terrainBoundaryMatches(tile, *oldNeighbor, dx, dy)) continue;
                if (!candidates.contains(other) || !terrainBoundaryMatches(tile, *next->second, dx, dy)) {
                    candidate.blocked = true;
                } else {
                    candidate.neighbors.push_back(other);
                }
            }
        }
    }
    std::set<TerrainTileId> accepted;
    for (const auto& [id, candidate] : candidates) {
        if (accepted.contains(id)) continue;
        std::vector<TerrainTileId> frontier{id};
        std::set<TerrainTileId> group{id};
        bool ready = true;
        while (!frontier.empty() && ready) {
            const auto& member = candidates.at(frontier.back());
            frontier.pop_back();
            ready = !member.blocked;
            for (const auto& neighbor : member.neighbors) {
                if (!accepted.contains(neighbor) && group.insert(neighbor).second) frontier.push_back(neighbor);
            }
        }
        if (!ready) continue;
        // A connected group may exceed the normal upload allowance. Upload
        // it as the only group so a shared edge never changes in two waves.
        if (!accepted.empty() && accepted.size() + group.size() > uploadLimit) continue;
        accepted.insert(group.begin(), group.end());
        if (accepted.size() >= uploadLimit) break;
    }
    return {accepted.begin(), accepted.end()};
}

std::size_t Renderer::Impl::prepareTerrain(View view, int width, int height) {
    const terrain_trace::Scope preparation("terrain_draw_preparation");
    terrainUploadPending_ = false;
    terrainTransitionPending_ = false;
    blockedReliefHeadroom_.reset();
    blockedReliefOffscreen_.reset();
    const auto previousAdmission = std::exchange(nextTerrainAdmission_, std::nullopt);
    // Stop resubmitting terrain while chart uploads need its allocations.
    // The pending terrain fences can then retire and make the chart retryable.
    const bool chartWaiting = blockedChartGeometryTerrain_ || blockedChartRasterTerrain_;
    const bool missingCoverage = !shadesChart(view) && protectsNauticalCoverage(view) &&
        chartGeometryLimit_ == ChartGeometryLimit::coverage;
    const bool drawTerrain = depthFormat_ != VK_FORMAT_UNDEFINED && showsRelief(view, width, height) && !wantedTerrain_.empty() &&
        !chartWaiting && !missingCoverage;
    const auto frameStarted = Clock::now();
    if (terrainStartup_ == TerrainStartup::blending &&
        (terrainStartupPresentedPhase_ == 65535 || !drawTerrain || !terrain_.contains(TerrainTileId{}))) {
        finishTerrainStartup(frameStarted);
    }
    if (terrainReplacementStart_ && (!drawTerrain || terrainReplacementPresentedPhase_ == 65535)) {
        for (auto& [id, geometry] : terrain_) {
            if (!geometry.previous) continue;
            retireTerrainTexture(std::move(geometry.previous->texture));
            geometry.previous.reset();
        }
        terrainReplacementStart_.reset();
    }
    if (!drawTerrain) {
        visibleTerrain_.clear();
        settledTerrainView_.reset();
        terrainCoverageDirty_ |= previousAdmission.has_value();
        return 0;
    }

    // Existing textures can still draw if some chart geometry failed to fit.
    // Leave the freed space available for chart retries before uploading more.
    const bool chartLimited = chartGeometryLimit_ != ChartGeometryLimit::none ||
        visibilityReport_.resourceLimitedRasterPages != 0;
    const auto frameView = std::tuple{view, width, height};
    // The settled draw list retains geometry pointers. Uploads, evictions
    // and new wanted generations invalidate it through the coverage flag.
    if (!chartLimited && !terrainCoverageDirty_ && settledTerrainView_ == frameView) return 0;
    settledTerrainView_.reset();
    visibleTerrain_.clear();
    constexpr std::size_t maxUploads = 8;
    // Initial coarse presentation may already have a prepared hierarchy
    // waiting behind it. These small fixed-size textures share one submit.
    const bool staging = terrainStartup_ == TerrainStartup::staging ||
        (terrainStartup_ == TerrainStartup::awaitingRoot && terrainHierarchyPending_.has_value());
    const auto uploadLimit = staging ? 24U : maxUploads;
    constexpr std::size_t maxCachedTiles = 384;
    std::size_t uploaded{}, limited{};
    const auto recordUpload = [&](Clock::time_point started, std::size_t count) {
        uploaded += count;
        geometryActivity_.reliefUploads += count;
        // The coordinated cut remains fixed until its final presentation.
        // Newly uploaded descendants can be used immediately after it.
        terrainCoverageDirty_ |= terrainStartup_ != TerrainStartup::blending;
        if (options_.profile) {
            profile_.reliefUploads += count;
            profile_.reliefUploadBytes += count * HeightTile::side * HeightTile::side * 4;
            profile_.reliefUpload += millis(Clock::now() - started);
        }
    };
    const auto retryUpload = [&] {
        // A pan or a switch to terrain can leave whole chart pages idle
        // below the chart cache limit but above the shared GPU allowance.
        if (reclaimTerrain()) terrainUploadPending_ = true;
        else if (!blockedReliefHeadroom_) {
            // Reclaim at most one extra chart page per frame. Never wait on
            // the render thread for a previous submission to finish.
            if (releaseUnusedPages(true)) terrainUploadPending_ = true;
            for (const auto& page : pages_) {
                if (!page->basemap && page->lastUse > completedSerial_ && page->lastUse < serial_) {
                    blockedReliefOffscreen_ = std::min(page->lastUse, blockedReliefOffscreen_.value_or(page->lastUse));
                }
            }
        }
        const auto headroom = gpuUploadHeadroom();
        blockedReliefHeadroom_ = std::min(headroom, blockedReliefHeadroom_.value_or(headroom));
        for (const auto& [cached, entry] : terrain_) {
            const auto use = entry.texture->lastUse;
            if (cached.zoom && !wantedTerrain_.contains(cached) && use > completedSerial_) {
                blockedReliefOffscreen_ = std::min(use, blockedReliefOffscreen_.value_or(use));
            }
        }
    };

    bool startTransition = false;
    if (terrainStartup_ == TerrainStartup::complete && !terrainReplacementStart_ && !chartLimited) {
        auto batch = terrainReplacementBatch(maxUploads);
        std::vector<std::unique_ptr<Texture>> textures;
        textures.reserve(batch.size());
        const auto started = Clock::now();
        try {
            for (const auto& id : batch) textures.push_back(createTerrainTexture(*wantedTerrain_.at(id)));
        } catch (const GpuBudgetExceeded&) {
            textures.clear();
            limited += batch.size();
            batch.clear();
            retryUpload();
        }
        for (std::size_t i = 0; i < batch.size(); ++i) {
            const auto id = batch[i];
            auto& geometry = terrain_.at(id);
            geometry.previous.emplace(TerrainPreviousSurface{geometry.source.lock(), std::move(geometry.texture)});
            geometry.source = wantedTerrain_.at(id);
            geometry.texture = std::move(textures[i]);
        }
        startTransition = !batch.empty();
        if (startTransition) recordUpload(started, batch.size());
    }

    const auto footprintStarted = terrain_trace::now();
    const Point size{static_cast<double>(width), static_cast<double>(height)};
    const auto expanded = displayedSize(view, size);
    const auto viewport = viewportBounds(view, expanded);
    terrain_trace::duration("terrain_viewport_footprint", footprintStarted);
    using TerrainRequest = decltype(wantedTerrain_)::value_type;
    std::vector<const TerrainRequest*> pending;
    bool deferredReplacement = false;
    for (const auto& request : wantedTerrain_) {
        const auto& [id, tile] = request;
        if (chartLimited || (id.zoom && !terrain_.contains(TerrainTileId{}) && pending.empty())) break;
        if (terrainStartup_ == TerrainStartup::blending && terrainStartupTiles_.contains(id)) continue;
        const auto resident = terrain_.find(id);
        const auto previous = resident == terrain_.end() ? nullptr : resident->second.source.lock();
        if (previous && (previous == tile || (previous->elevations == tile->elevations &&
                previous->classification == tile->classification))) {
            resident->second.source = tile;
            continue;
        }
        // Never restart admission against the parent. A visible replacement
        // waits until it can transition alongside its affected neighbors.
        if (previous && resident->second.lastDraw != 0 && resident->second.lastDraw == lastTerrainDraw_) {
            deferredReplacement = true;
            continue;
        }
        pending.push_back(&request);
    }

    // The loader keeps a guard band around the visible extent. Give visible
    // requests first use of a limited upload batch while preserving zoom
    // order within each group.
    if (!staging && terrain_.contains(TerrainTileId{}) && uploaded < uploadLimit &&
        pending.size() > uploadLimit - uploaded) {
        std::stable_partition(pending.begin(), pending.end(), [&](const auto* request) {
            return terrainIntersectsViewport(request->first, viewport);
        });
    }
    for (const auto* request : pending) {
        const auto& [id, tile] = *request;
        if (id.zoom && !terrain_.contains(TerrainTileId{})) break;
        const auto resident = terrain_.find(id);
        if (uploaded >= uploadLimit) {
            terrainUploadPending_ = true;
            ++limited;
            continue;
        }
        if (terrain_.size() >= maxCachedTiles && resident == terrain_.end() && !reclaimTerrain()) {
            ++limited;
            continue;
        }
        const auto started = Clock::now();
        try {
            auto texture = createTerrainTexture(*tile);
            if (resident == terrain_.end()) {
                terrain_.emplace(id, TerrainGeometry{tile, std::move(texture)});
            } else {
                auto& geometry = resident->second;
                if (geometry.previous) {
                    retireTerrainTexture(std::move(geometry.previous->texture));
                    geometry.previous.reset();
                }
                retireTerrainTexture(std::move(geometry.texture));
                geometry.source = tile;
                geometry.texture = std::move(texture);
            }
        } catch (const GpuBudgetExceeded&) {
            retryUpload();
            ++limited;
            continue;
        }
        recordUpload(started, 1);
    }

    const auto now = Clock::now();
    advanceTerrainStartup(now, viewport, uploaded > 0 && !startTransition && !terrainReplacementStart_);
    const bool blendingStartup = terrainStartup_ == TerrainStartup::blending;
    if (terrainStartup_ == TerrainStartup::staging || blendingStartup) terrainTransitionPending_ = true;
    std::uint32_t startupPhase = 65535;
    if (blendingStartup) {
        const auto phase = std::clamp(std::chrono::duration<double>(now - *terrainStartupTime_) /
                                     terrainRefinementDuration, 0.0, 1.0);
        const auto nextPhase = static_cast<std::uint32_t>(std::lround(65535 * phase * phase * (3.0 - 2.0 * phase)));
        // Keep an intermediate presentation even when one Vulkan frame
        // used the entire time interval.
        startupPhase = std::min(nextPhase, terrainStartupPresentedPhase_ + 32768);
        terrainCoverageDirty_ |= (startupPhase == 0) != (terrainStartupPhase_ == 0);
        terrainStartupPhase_ = startupPhase;
        terrain_trace::instant("startup_hierarchy_morph", {}, startupPhase);
    }
    if (startTransition) {
        terrainReplacementStart_ = now;
        terrainReplacementPresentedPhase_ = 0;
    }
    std::uint32_t replacementPhase = 65535;
    if (terrainReplacementStart_) {
        const std::chrono::duration<double> elapsed = now - *terrainReplacementStart_;
        const std::chrono::duration<double> duration = terrainSourceTransitionDuration;
        const double phase = std::clamp(elapsed / duration, 0.0, 1.0);
        const auto nextPhase = static_cast<std::uint32_t>(std::lround(65535 * phase * phase * (3.0 - 2.0 * phase)));
        // Base the step on a successful presentation. A delayed frame
        // cannot skip the transition or retire the source it still shows.
        replacementPhase = std::min(nextPhase, terrainReplacementPresentedPhase_ + 21845);
        terrainReplacementPhase_ = replacementPhase;
        terrainTransitionPending_ = true;
        terrain_trace::instant("source_replacement_morph", {}, replacementPhase);
    }
    if (terrainCoverageDirty_ || terrainCoverageViewport_ != viewport ||
        (previousAdmission && now >= *previousAdmission)) {
        buildTerrainCoverage(view, height, viewport, now);
    }
    const terrain_trace::Scope drawList("terrain_draw_list");
    const auto basis = viewBasis(view);
    const Point forward{-basis.horizontal.y, basis.horizontal.x};
    const auto projection = ReliefProjection(view, height);
    const auto eye = terrainLodCamera(view);
    const Point clipHalf{width * view.metersPerPixel * 0.5, height * view.metersPerPixel * 0.5};
    const auto sine = std::abs(projection.sine);
    const auto cosine = std::abs(projection.cosine);
    const double lift = sine > 0.0 && !shadesChart(view) ? sine * projection.heightLimit : 0.0;
    constexpr double anchorSpan = worldWidth / HeightTile::intervals;
    constexpr double projectionRoundoff = 8.0 * std::numeric_limits<float>::epsilon();
    terrainDepthHalfSpan_ = 1.0;
    std::vector<float> edgeAdmissions(4 * terrainCoverage_.size());
    for (auto draw : terrainCoverage_) {
        auto box = terrainTileBounds(terrainRegion(draw));
        const auto nearest = std::round((view.center.x - box.center().x) / worldWidth);
        for (int copy = -1; copy <= 1; ++copy) {
            draw.shift = (nearest + copy) * worldWidth;
            const Bounds shown{box.west + draw.shift, box.south, box.east + draw.shift, box.north};
            if (!shown.intersects(viewport)) continue;
            draw.sourceContributes = !draw.id.zoom;
            draw.sourceAdmitted = !draw.id.zoom;
            draw.replacementPhase = replacementPhase;
            if (draw.id.zoom && blendingStartup) {
                draw.startupBlend = true;
                draw.replacementPhase = startupPhase;
                terrain_trace::instant("startup_tile_morph", draw.id, startupPhase);
                const Bounds visible{std::max(shown.west, viewport.west), std::max(shown.south, viewport.south),
                                     std::min(shown.east, viewport.east), std::min(shown.north, viewport.north)};
                draw.sourceContributes = startupPhase > 0 && terrainLodDistance(eye, visible) < terrainLodEnd(draw.id.zoom);
                draw.sourceAdmitted = startupPhase == 65535 && draw.sourceContributes;
            } else if (draw.id.zoom) {
                if (!draw.geometry->exposed) {
                    draw.geometry->exposed = now;
                    terrain_trace::instant("tile_admission_started", draw.id, static_cast<std::int64_t>(serial_));
                }
                const std::chrono::duration<float> elapsed = now - *draw.geometry->exposed;
                const std::chrono::duration<float> duration = terrainRefinementDuration;
                const auto phase = 1.0F - std::min(elapsed / duration, 1.0F);
                draw.admissionMorph = std::round(65535.0F * phase) / 65535.0F;
                const auto ready = *draw.geometry->exposed + terrainRefinementDuration;
                if (now < ready) {
                    terrainTransitionPending_ = true;
                    nextTerrainAdmission_ = std::min(ready, nextTerrainAdmission_.value_or(ready));
                    terrain_trace::instant("parent_child_morph", draw.id,
                                           static_cast<std::int64_t>(std::lround(65535.0F * phase)));
                }
                if (draw.admissionMorph < 1.0F) {
                    const Bounds visible{std::max(shown.west, viewport.west), std::max(shown.south, viewport.south),
                                         std::min(shown.east, viewport.east), std::min(shown.north, viewport.north)};
                    draw.sourceContributes = terrainLodDistance(eye, visible) < terrainLodEnd(draw.id.zoom);
                    draw.sourceAdmitted = now >= ready && draw.sourceContributes;
                }
                for (const auto group : draw.edgeGroups) {
                    edgeAdmissions[group] = std::max(edgeAdmissions[group], draw.admissionMorph);
                }
            }
            const auto center = shown.center();
            const Point half{(shown.east - shown.west) / 2, (shown.north - shown.south) / 2};
            const Point offset{center.x - view.center.x, center.y - view.center.y};
            const auto along = std::abs(dot(offset, forward));
            const auto halfForward = std::abs(forward.x) * half.x + std::abs(forward.y) * half.y;
            const auto depth = (along + halfForward) * projection.sine + projection.heightLimit * projection.cosine;
            terrainDepthHalfSpan_ = std::max(terrainDepthHalfSpan_, depth);
            // The parent's collapsed knots stay inside each aligned patch. Use the full
            // shader height limit for both source transitions and normal terrain.
            // Guard against rounding in the shader's float lattice origin and projection.
            const auto guard = 2.0 * view.metersPerPixel + projectionRoundoff *
                (std::abs(offset.x) + std::abs(offset.y) + half.x + half.y + 2.0 * anchorSpan);
            const auto halfRight = std::abs(basis.horizontal.x) * half.x + std::abs(basis.horizontal.y) * half.y;
            draw.outsideClip = std::abs(dot(offset, basis.horizontal)) - halfRight > clipHalf.x + guard ||
                (std::isfinite(lift) &&
                 (along - halfForward) * cosine - lift > clipHalf.y + guard + projectionRoundoff * lift);
            visibleTerrain_.push_back(draw);
        }
    }
    const terrain_trace::Scope edgeState("terrain_edge_corner_state");
    struct CornerPhase {
        TerrainEdge mode{};
        float phase{};
        bool locked{};
        int coarsest{maximumTerrainZoom};
        int finest{};
    };
    std::vector<CornerPhase> corners(terrainCornerGroupCount_);
    for (const auto& draw : visibleTerrain_) {
        for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
            auto& phase = corners[draw.cornerGroups[corner]];
            const auto mode = [&](int side) { return static_cast<TerrainEdge>((draw.edgeModes >> (2 * side)) & 3U); };
            phase.coarsest = std::min(phase.coarsest, draw.id.zoom);
            phase.finest = std::max(phase.finest, draw.id.zoom);
            for (const auto side : terrainCornerSides[corner]) {
                if (mode(side) == TerrainEdge::collapse) phase.coarsest = std::min(phase.coarsest, draw.id.zoom - 1);
            }
            const auto lock = draw.cornerLocks[corner];
            if (lock >= 0) {
                phase.mode = mode(lock);
                phase.phase = edgeAdmissions[draw.edgeGroups[lock]];
                phase.locked = true;
            } else if (!phase.locked) {
                for (const auto side : terrainCornerSides[corner]) {
                    phase.mode = std::max(phase.mode, mode(side));
                    phase.phase = std::max(phase.phase, edgeAdmissions[draw.edgeGroups[side]]);
                }
            }
        }
    }
    for (auto& draw : visibleTerrain_) {
        for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
            const auto& phase = corners[draw.cornerGroups[corner]];
            const bool collapse = draw.id.zoom > phase.coarsest;
            if (!collapse && (draw.id.zoom < phase.finest || phase.mode == TerrainEdge::pin)) {
                draw.pinnedCorners |= 1U << corner;
            }
            const auto value = collapse ? 255U : static_cast<std::uint32_t>(std::lround(255.0F * phase.phase));
            draw.cornerAdmissions |= value << (8 * corner);
        }
        for (std::size_t side = 0; side < draw.edgeGroups.size(); ++side) {
            const auto admission = static_cast<std::uint32_t>(std::lround(255.0F * edgeAdmissions[draw.edgeGroups[side]]));
            draw.edgeAdmissions |= admission << (8 * side);
        }
        draw.parentGrid = terrainUsesParentGrid(draw, eye);
    }
    if (!chartLimited && !deferredReplacement && limited == 0 && !terrainTransitionPending_ &&
        terrainStartup_ == TerrainStartup::complete) {
        settledTerrainView_ = frameView;
    }
    return limited;
}

std::size_t Renderer::Impl::gpuUploadHeadroom() const {
    if (!options_.resources) return 0;
    const auto usage = options_.resources->snapshot();
    const auto available = [](std::size_t capacity, std::size_t used) { return capacity - std::min(capacity, used); };
    const auto gpuFree = available(usage.budget.gpuBytes, usage.gpuBytes);
    if (usage.budget.sharedBytes == 0) return gpuFree;
    const auto sharedFree = available(available(usage.budget.sharedBytes, usage.cpuBytes), usage.gpuBytes);
    return std::min(gpuFree, sharedFree);
}

bool Renderer::Impl::pollCompletedFrames() {
    const auto previous = completedSerial_;
    for (const auto& frame : frames_) {
        if (frame.serial <= completedSerial_) continue;
        const auto status = vkGetFenceStatus(device_, frame.ready);
        if (status == VK_NOT_READY) continue;
        check(status, "Vulkan relief retirement frame status");
        completedSerial_ = frame.serial;
    }
    return completedSerial_ != previous;
}

bool Renderer::Impl::reliefUploadMayRetry() {
    if (terrainUploadPending_) return true;
    if (!blockedReliefHeadroom_) return false;
    if (pollCompletedFrames()) {
        releaseCompletedTextures();
        releaseEmptyPages();
    }
    return gpuUploadHeadroom() > *blockedReliefHeadroom_ ||
           (blockedReliefOffscreen_ && *blockedReliefOffscreen_ <= completedSerial_);
}

std::size_t Renderer::Impl::recordTerrain(VkCommandBuffer commands, View view, ViewBasis basis,
                                         int width, int height) const {
    if (visibleTerrain_.empty() || view.relief.opacity <= 0.0F ||
        (!view.relief.showLand && !view.relief.showWater)) return 0;
    const terrain_trace::Scope recording("terrain_draw_record");
    const auto projection = ReliefProjection(view, height);
    const auto eye = terrainLodCamera(view);
    const float right = static_cast<float>(basis.horizontal.x);
    const float forward = static_cast<float>(basis.horizontal.y);
    const std::uint32_t flags = static_cast<unsigned>(view.relief.showLand) |
        (static_cast<unsigned>(view.relief.showWater) << 1) |
        (static_cast<unsigned>(shadesChart(view)) << 2) |
        (static_cast<unsigned>(view.relief.mode == ReliefPresentation::exploration) << 3);
    TerrainTransform transform{
        {}, {right, forward}, {},
        {static_cast<float>(2.0 / (width * view.metersPerPixel)),
         static_cast<float>(-2.0 / (height * view.metersPerPixel))},
        0, static_cast<float>(projection.cosine), static_cast<float>(projection.sine),
        static_cast<float>(0.49 / terrainDepthHalfSpan_), static_cast<float>(view.center.y),
        static_cast<float>(projection.heightLimit), projection.landExaggeration, projection.depthExaggeration,
        reliefSunDirection(view.relief), view.relief.shadeStrength, view.relief.opacity,
        reliefPaletteLight(requestedBasemapPalette_), flags};
    transform.lodEyeOffset = {
        static_cast<float>(std::remainder(eye.observer.x - view.center.x, worldWidth)),
        static_cast<float>(eye.observer.y - view.center.y)};
    transform.lodEyeHeight = static_cast<float>(eye.height);
    const auto coarsest = std::ranges::min_element(visibleTerrain_, {}, [](const auto& draw) { return draw.id.zoom; });
    const auto anchorStep = std::ldexp(worldWidth / HeightTile::intervals, -coarsest->id.zoom);
    const Point origin{-std::remainder(view.center.x + worldWidth * 0.5, anchorStep),
                       -std::remainder(view.center.y + worldWidth * 0.5, anchorStep)};
    transform.origin = {static_cast<float>(origin.x), static_cast<float>(origin.y)};
    const auto pipeline = shadesChart(view) ? terrainShadePipeline_ : terrainPipeline_;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindIndexBuffer(commands, terrainIndices_.buffer, 0, VK_INDEX_TYPE_UINT16);
    std::size_t recorded{};
    for (const auto& draw : visibleTerrain_) {
        // Keep these patches in the lattice and morph computations that adjacent draws share.
        if (draw.outsideClip) continue;
        const auto tile = terrainTileBounds(draw.id);
        const auto step = std::ldexp(worldWidth / HeightTile::intervals, -draw.id.zoom);
        transform.step = static_cast<float>(step);
        // Equivalent geographic knots use one integer lattice expression,
        // even when the neighboring draw uses half or twice this step.
        transform.latticeOrigin = {
            static_cast<std::int32_t>(std::llround((tile.west + draw.shift - view.center.x - origin.x) / step)),
            static_cast<std::int32_t>(std::llround((tile.north - view.center.y - origin.y) / step))};
        if (draw.startupBlend) {
            transform.startupOffset = {draw.id.x * HeightTile::intervals, draw.id.y * HeightTile::intervals};
        }
        const auto childPosition = static_cast<std::uint32_t>(draw.id.x % 2 + 2 * (draw.id.y % 2));
        transform.flags = flags | (static_cast<std::uint32_t>(draw.quadrant) << 4) | (childPosition << 7) |
            (draw.replacementPhase << 9) | (static_cast<std::uint32_t>(draw.geometry->previous.has_value()) << 25) |
            (static_cast<std::uint32_t>(draw.parent->previous.has_value()) << 26) | (draw.pinnedCorners << 27);
        transform.edgeModes = draw.edgeModes | (draw.cornerAdmissions & 0xffffff00U);
        transform.inverseLodEnd = draw.id.zoom ? static_cast<float>(1.0 / terrainLodEnd(draw.id.zoom)) : 0.0F;
        transform.patchAdmission = (draw.cornerAdmissions & 255U) << 16 |
            static_cast<std::uint32_t>(std::lround(65535.0F * draw.admissionMorph));
        if (draw.startupBlend) transform.patchAdmission |= static_cast<std::uint32_t>(draw.id.zoom) << 24;
        transform.edgeAdmissions = draw.edgeAdmissions;
        vkCmdPushConstants(commands, terrainLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(transform), &transform);
        const auto previousDescriptor = [](const TerrainGeometry& geometry) {
            return geometry.previous ? geometry.previous->texture->descriptor : geometry.texture->descriptor;
        };
        const std::array descriptors{draw.geometry->texture->descriptor, draw.parent->texture->descriptor,
                                     draw.startupBlend ? terrain_.at(TerrainTileId{}).texture->descriptor :
                                         previousDescriptor(*draw.geometry), previousDescriptor(*draw.parent)};
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainLayout_, 0,
                                descriptors.size(), descriptors.data(), 0, nullptr);
        const auto stride = draw.parentGrid ? parentIndicesPerQuadrant : terrainIndicesPerQuadrant;
        const auto offset = draw.parentGrid ? 4 * terrainIndicesPerQuadrant : 0;
        const auto quadrant = draw.quadrant == wholeTerrainTile ? 0 : draw.quadrant;
        vkCmdDrawIndexed(commands, terrainIndexCount(draw), 1, offset + quadrant * stride, 0, 0);
        ++recorded;
    }
    terrain_trace::instant("terrain_draw_calls", {}, recorded);
    return recorded;
}

std::size_t Renderer::Impl::recordRelief(VkCommandBuffer commands, View view, ViewBasis basis,
                                        int width, int height, std::span<const VisibleTile> coastline,
                                        std::span<const VisibleTile> fills) const {
    const bool protectChart = protectsNauticalCoverage(view);
    if (visibleTerrain_.empty() || view.relief.opacity <= 0.0F ||
        (!view.relief.showLand && !view.relief.showWater)) {
        // Fills are selected only when nautical overlays are enabled. Keep
        // them as a fallback while waiting for the first drawable patch.
        return recordBackground(commands, view, basis, width, height, coastline, false) +
               recordNative(commands, view, basis, width, height, fills);
    }

    const auto depthRange = [&](float minimum, float maximum) {
        const VkViewport viewport{0, 0, static_cast<float>(extent_.width), static_cast<float>(extent_.height),
                                  minimum, maximum};
        vkCmdSetViewport(commands, 0, 1, &viewport);
    };
    std::size_t draws{};
    if (view.relief.opacity < 1.0F || !view.relief.showLand || !view.relief.showWater) {
        draws += recordBackground(commands, view, basis, width, height, coastline, false);
        if (!protectChart) draws += recordNative(commands, view, basis, width, height, fills);
    }
    constexpr float chartDepth = 0.5F;
    if (protectChart) {
        // Exact active ENC coverage and its areas write reserved depth
        // before the approximate visual terrain, preserving nautical colors.
        depthRange(chartDepth, chartDepth);
        draws += recordNative(commands, view, basis, width, height, fills, false, false, nullptr, true);
    }
    depthRange(chartDepth, 1);
    draws += recordTerrain(commands, view, basis, width, height);
    depthRange(0, 1);
    return draws + recordBackground(commands, view, basis, width, height, coastline, true);
}

bool Renderer::Impl::coveredByHigherChart(std::size_t chartIndex, Point anchor, Bounds viewport) const {
    for (auto i = active_.size(); i > chartIndex + 1; --i) {
        const auto& chart = *active_[i - 1]->chart;
        if (chart.rasterPage) continue;
        if (!chartMeshCovers(chart.bounds, chart.meshPage, viewport)) continue;
        const auto shift = std::round((anchor.x - chart.bounds.center().x) / worldWidth) * worldWidth;
        const Point local{anchor.x - shift, anchor.y};
        if (chart.bounds.west <= local.x && local.x <= chart.bounds.east &&
            chart.bounds.south <= local.y && local.y <= chart.bounds.north &&
            coverageContains(chart, anchor)) return true;
    }
    return false;
}

void Renderer::Impl::inspectAnnotation(const Chart& chart, LayoutKind kind, Bounds bounds, VisibilityCause cause,
                                        double scaleLimit) {
    if (!visibilityProbe_ || visibilityFindings_.size() >= 16) return;
    const auto [x, y] = *visibilityProbe_;
    if (bounds.intersects({x - 6, y - 6, x + 6, y + 6})) {
        visibilityFindings_.push_back({chart.name, cause, kind, scaleLimit});
    }
}

void Renderer::Impl::selectChartAnnotations(const ViewFootprint& footprint, ViewBasis basis, Bounds screen,
                                             bool relief, bool world, bool showLabels) {
    const auto start = Clock::now();
    const auto view = footprint.view();
    const double groundMpp = groundMetresPerPixel(view);
    const auto settings = display_.visibility;
    auto& candidates = screenAnnotations_;
    auto& draws = annotationDraws_;
    auto& ordered = annotationOrder_;
    auto& freeDraws = freeAnnotationDraws_;
    auto& paint = annotationPaint_;
    candidates.clear();
    draws.clear();
    ordered.clear();
    freeDraws.clear();
    paint.clear();
    visibleHistory_.clear();
    std::unordered_map<std::uint64_t, std::size_t> groups;
    std::map<AnchoredFeatureKey, std::size_t> hazardDepthGroups;
    std::map<AnchoredFeatureKey, std::size_t> bodies;
    std::size_t lastChart = active_.size();
    double lastShift{};
    std::uint64_t syntheticGroup = std::uint64_t{1} << 32U;
    std::size_t sequence{}, optionalCount{};
    bool pressured = false;
    bool reordered = false;
    bool chartGeometry = false;
    const bool probe = visibilityProbe_.has_value();
    const auto hazardGeneralization = settings.mode == DeclutterMode::full ? 0.0 :
        std::clamp(std::log2(std::max(1.0, groundMpp / 2)) / 2, 0.0, 1.0);

    const auto priorityRank = [&](const ScreenAnnotation& entry) {
        return std::tuple{-entry.priority, entry.rank, active_.size() - entry.chartIndex,
                          entry.stable, entry.anchor.x, entry.anchor.y, entry.order};
    };
    const auto compare = [&](std::size_t a, std::size_t b) {
        return std::tuple{priorityRank(candidates[a]), a} < std::tuple{priorityRank(candidates[b]), b};
    };
    std::set<std::size_t, decltype(compare)> optionalPriority(compare);
    const auto assessment = [&](const VisibilityMetadata& feature, std::uint64_t stable) {
        return evaluateVisibility(feature, groundMpp, settings, recentlyVisible_.contains(stable));
    };
    const auto explain = [&](const Chart& chart, const LayoutRange& range, const VisibleTile& draw,
                             VisibilityAssessment decision, float tileLimit = 0) {
        if (!probe || visibilityFindings_.size() >= 16) return;
        auto cause = VisibilityCause::scale;
        switch (decision.reason()) {
        case VisibilityRejection::none: break;
        case VisibilityRejection::sourceScale:
            cause = range.visibility.source == ScaleSource::s101 ? VisibilityCause::scaleMinimum
                                                                 : VisibilityCause::sourceScamin;
            break;
        case VisibilityRejection::ruleScale: cause = VisibilityCause::portrayalScale; break;
        case VisibilityRejection::compilationScale: cause = VisibilityCause::compilationScale; break;
        case VisibilityRejection::semanticScale: cause = VisibilityCause::semanticScale; break;
        case VisibilityRejection::displayMode: cause = VisibilityCause::displayMode; break;
        }
        inspectAnnotation(chart, range.kind, annotationBounds(draw, view, basis, relief), cause,
                          decision.rejected ? decision.limit : tileLimit);
    };
    const auto addDraw = [&](std::size_t index, const VisibleTile& draw) {
        auto& candidate = candidates[index];
        const bool geometry = !relief && candidate.kind == LayoutKind::geometry;
        chartGeometry |= geometry;
        const AnnotationDraw item{draw, index, sequence++, geometry ? visible_.size() : noAnnotation,
                                  candidate.firstDraw};
        if (freeDraws.empty()) {
            candidate.firstDraw = draws.size();
            draws.push_back(item);
        } else {
            candidate.firstDraw = freeDraws.back();
            freeDraws.pop_back();
            draws[candidate.firstDraw] = item;
        }
    };
    const auto limitCandidate = [&](const ScreenAnnotation& entry) {
        ++visibilityReport_.limitedAnnotations;
        if (probe) inspectAnnotation(*active_[entry.chartIndex]->chart, entry.kind, entry.pixels,
                                     VisibilityCause::annotationBudget);
    };
    const auto admit = [&](ScreenAnnotation entry) -> std::optional<std::size_t> {
        if (entry.visibility.mandatory || optionalCount < maxOptionalAnnotations) {
            const auto index = candidates.size();
            candidates.push_back(entry);
            if (!entry.visibility.mandatory) {
                ++optionalCount;
                if (pressured) optionalPriority.insert(index);
            }
            return index;
        }
        // Allocate an ordered admission index only when the optional budget fills.
        // Required marks never enter it.
        if (!pressured) {
            pressured = true;
            for (std::size_t index = 0; index < candidates.size(); ++index) {
                if (!candidates[index].visibility.mandatory) optionalPriority.insert(index);
            }
        }
        const auto lowest = std::prev(optionalPriority.end());
        const auto index = *lowest;
        const auto& displaced = candidates[index];
        if (!(priorityRank(entry) < priorityRank(displaced))) {
            limitCandidate(entry);
            return {};
        }
        limitCandidate(displaced);
        optionalPriority.erase(lowest);
        if (displaced.hazardDepth) {
            hazardDepthGroups.erase(anchoredFeature(displaced, displaced.visibility.feature));
        } else if (displaced.chartIndex == lastChart && displaced.shift == lastShift) {
            groups.erase(displaced.order);
        }
        for (auto item = displaced.firstDraw; item != noAnnotation; item = draws[item].next) {
            draws[item].annotation = noAnnotation;
            freeDraws.push_back(item);
        }
        candidates[index] = entry;
        optionalPriority.insert(index);
        reordered = true;
        return index;
    };
    const auto collect = [&](const LayoutRange& range, const VisibleTile& draw) {
        const auto chartIndex = *draw.chartIndex;
        const auto& chart = *active_[chartIndex]->chart;
        const auto& tile = *draw.tile;
        auto feature = range.visibility;
        const bool geographical = feature.category == VisibilityClass::geographic ||
                                  feature.category == VisibilityClass::majorGeographic;
        if (!feature.mandatory && geographical && !showLabels) return;
        // The catalogue emits unit-specific digits on the symbols layer.
        // Keep the hazard body and its depth readout as separate footprints.
        const bool hazardDepth = settings.mode != DeclutterMode::full && feature.feature != 0 &&
            tile.layer == ChartLayer::symbols &&
            tile.soundingUnit != SoundingUnit::any && isPointSymbol(range.kind) &&
            (feature.category == VisibilityClass::hazard || feature.category == VisibilityClass::localMark);
        const auto kind = hazardDepth ? LayoutKind::text : range.kind;
        if (hazardDepth) {
            feature.mandatory = false;
            feature.category = VisibilityClass::sounding;
        }
        ++visibilityReport_.annotationCandidates;
        if (world && groundMpp > 2'000 && !feature.mandatory &&
            feature.category != VisibilityClass::majorGeographic) {
            ++visibilityReport_.semanticAnnotations;
            if (probe) inspectAnnotation(chart, range.kind, annotationBounds(draw, view, basis, relief),
                                         VisibilityCause::worldView);
            return;
        }
        const auto stable = hazardDepth ? visibilityKey(chart, feature.feature, kind) : visibilityKey(chart, range);
        if (const auto decision = assessment(feature, stable); decision.rejected) {
            if (decision.reason() == VisibilityRejection::sourceScale ||
                decision.reason() == VisibilityRejection::ruleScale) {
                ++visibilityReport_.scaleAnnotations;
            } else {
                ++visibilityReport_.semanticAnnotations;
            }
            explain(chart, range, draw, decision);
            return;
        }
        if (lastChart != chartIndex || lastShift != draw.shift) {
            groups.clear();
            lastChart = chartIndex;
            lastShift = draw.shift;
        }
        const auto& corner = tile.vertices[draw.firstVertex];
        const Point anchor{tile.origin.x + draw.shift + corner.x, tile.origin.y + corner.y};
        using enum SymbolAtlas::PointDetail;
        auto detail = none;
        if (hazardGeneralization > 0 && isPointSymbol(kind) && tile.layer == ChartLayer::symbols && chart.atlas) {
            const auto& details = chart.atlas->detailSymbols;
            const auto found = std::ranges::find_if(details, [&](const SymbolAtlas::DetailSymbol& symbol) {
                return corner.u == symbol.u && corner.v == symbol.v;
            });
            if (found != details.end()) detail = found->detail;
        }
        const bool compactable = hazardGeneralization > 0 && isPointSymbol(kind) &&
            std::ranges::all_of(std::span{tile.vertices}.subspan(draw.firstVertex, draw.vertexCount),
                [&](const Vertex& vertex) {
                    return vertex.x == corner.x && vertex.y == corner.y && vertex.offsetScale <= 0;
                });
        const auto group = kind == LayoutKind::geometry ? syntheticGroup++ : range.group;
        const AnchoredFeatureKey depthKey{chartIndex, draw.shift, feature.feature, anchor.x, anchor.y};
        std::optional<std::size_t> grouped;
        if (hazardDepth) {
            if (const auto found = hazardDepthGroups.find(depthKey); found != hazardDepthGroups.end()) {
                grouped = found->second;
            }
        } else if (const auto found = groups.find(group); found != groups.end()) {
            grouped = found->second;
        }
        if (grouped) {
            auto& candidate = candidates[*grouped];
            candidate.pixels.merge(annotationBounds(draw, view, basis, relief));
            candidate.compactable &= compactable && candidate.anchor == anchor;
            if (candidate.detail == none) candidate.detail = detail;
            if (!candidate.visibility.mandatory) {
                if (pressured) optionalPriority.erase(*grouped);
                candidate.visibility.mandatory = feature.mandatory;
                if (feature.mandatory) --optionalCount;
                candidate.priority = std::max(candidate.priority, visibilityPriority(feature, groundMpp));
                if (pressured && !feature.mandatory) optionalPriority.insert(*grouped);
            }
            addDraw(*grouped, draw);
            return;
        }
        // Associated geometry inherits coverage at its controlling symbol. The first
        // point of a sector triangle is not necessarily the light's position.
        if (!feature.dependentGeometry && coveredByHigherChart(chartIndex, anchor, footprint.bounds())) {
            ++visibilityReport_.coveredAnnotations;
            if (probe) inspectAnnotation(chart, range.kind, annotationBounds(draw, view, basis, relief),
                                         VisibilityCause::coverage);
            return;
        }
        const auto bounds = annotationBounds(draw, view, basis, relief);
        if (!bounds.intersects(screen) && !isPointSymbol(kind)) return;
        const auto rank = std::isfinite(range.rank) ? range.rank : std::numeric_limits<float>::max();
        if (const auto index = admit({chartIndex, draw.shift, group, stable, anchor, bounds, rank, kind,
                                     range.movable, feature, visibilityPriority(feature, groundMpp), {}, 0,
                                     false, noAnnotation, tile.geometryController(range), hazardDepth, compactable,
                                     detail})) {
            candidates[*index].association = *index + 1;
            if (hazardDepth) hazardDepthGroups.emplace(depthKey, *index);
            else groups.emplace(group, *index);
            addDraw(*index, draw);
        }
    };

    // Avoid uploading hidden coverage and area meshes at the expense of
    // terrain. Keep the chart for startup, disabled surfaces and transparency.
    const bool showFills = protectsNauticalCoverage(view) || depthFormat_ == VK_FORMAT_UNDEFINED ||
        wantedTerrain_.empty() || visibleTerrain_.empty() || view.relief.opacity < 1.0F ||
        !view.relief.showLand || !view.relief.showWater;

    // Areas and lines stay in chart paint order. Only annotated ranges are
    // reordered for collision arbitration, then emitted in their original order.
    forEachVisibleTile(active_, footprint, [&](std::size_t chartIndex, const Tile& tile, double shift) {
        const auto makeDraw = [&](std::uint32_t first, std::uint32_t count) {
            return VisibleTile{&tile, shift, first, count, {}, {}, chartIndex};
        };
        if (relief && showFills && tile.layer == ChartLayer::coverage &&
            (protectsNauticalCoverage(view) || display_.shows(ChartLayer::coverage))) {
            // M_COVR/DataCoverage already subtracts the chart's no-data
            // rings. Keep its geometry even if the coverage layer is hidden.
            visible_.push_back(makeDraw(0, static_cast<std::uint32_t>(tile.vertices.size())));
            return;
        }
        if (!display_.shows(tile.layer, tile.soundingUnit)) {
            ++visibilityReport_.layerTiles;
            if (probe && (tile.soundingUnit == SoundingUnit::any || tile.soundingUnit == display_.soundingUnit)) {
                for (const auto& range : tile.layoutRanges) {
                    if (visibilityFindings_.size() >= 16) break;
                    const auto draw = makeDraw(range.firstVertex, range.vertexCount);
                    inspectAnnotation(*active_[chartIndex]->chart, range.kind,
                                      annotationBounds(draw, view, basis, relief), VisibilityCause::layer);
                }
            }
            return;
        }
        if (!probe && settings.mode != DeclutterMode::full && tile.maxStandardMpp > 0 &&
            groundMpp > tile.maxStandardMpp) {
            visibilityReport_.annotationCandidates += tile.layoutRanges.size();
            visibilityReport_.semanticAnnotations += tile.layoutRanges.size();
            return;
        }
        if (!relief) {
            std::uint32_t first = 0;
            for (const auto& range : tile.layoutRanges) {
                if (!world && range.firstVertex > first) visible_.push_back(makeDraw(first, range.firstVertex - first));
                first = range.firstVertex + range.vertexCount;
                collect(range, makeDraw(range.firstVertex, range.vertexCount));
            }
            if (!world && first < tile.vertices.size()) {
                visible_.push_back(makeDraw(first, static_cast<std::uint32_t>(tile.vertices.size()) - first));
            }
            return;
        }

        if (showFills) {
            for (const auto& range : tile.reliefRanges) {
                if (range.kind == ReliefKind::area) visible_.push_back(makeDraw(range.firstVertex, range.vertexCount));
            }
        }
        if (tile.layer == ChartLayer::contours) {
            // Explicit chart contours, including derived ENC safety contours,
            // stay in the nautical overlay even when the relief supplies the fill.
            const VisibilityMetadata feature{.category = VisibilityClass::routing};
            if (tile.layoutRanges.empty() && !tile.vertices.empty()) {
                const auto count = static_cast<std::uint32_t>(tile.vertices.size());
                collect({0, 0, count, 0, LayoutKind::geometry, false, feature}, makeDraw(0, count));
                return;
            }
        }

        auto eligible = tile.reliefRanges.begin();
        for (const auto& range : tile.layoutRanges) {
            const auto end = range.firstVertex + range.vertexCount;
            while (eligible != tile.reliefRanges.end() && eligible->firstVertex + eligible->vertexCount <= range.firstVertex) {
                ++eligible;
            }
            const auto allowed = [&](const ReliefRange& tag) {
                return tag.kind == ReliefKind::geographicLabel ||
                    (tag.kind == ReliefKind::buoy && groundMpp <= reliefBuoyGroundLimit);
            };
            if (range.visibility.mandatory || tile.layer == ChartLayer::contours) {
                collect(range, makeDraw(range.firstVertex, range.vertexCount));
                continue;
            }
            bool tagged = false;
            for (auto tag = eligible; tag != tile.reliefRanges.end() && tag->firstVertex < end; ++tag) {
                if (!allowed(*tag)) continue;
                tagged = true;
                const auto begin = std::max(tag->firstVertex, range.firstVertex);
                const auto last = std::min(tag->firstVertex + tag->vertexCount, end);
                collect(range, makeDraw(begin, last - begin));
            }
            if (!tagged && probe && visibilityFindings_.size() < 16) {
                const auto draw = makeDraw(range.firstVertex, range.vertexCount);
                inspectAnnotation(*active_[chartIndex]->chart, range.kind, annotationBounds(draw, view, basis, relief),
                                  VisibilityCause::reliefView);
            }
        }
    }, &visibilityReport_.scaleTiles, [&](std::size_t chartIndex, const Tile& tile, double shift) {
        if (!display_.shows(tile.layer, tile.soundingUnit)) return;
        visibilityReport_.annotationCandidates += tile.layoutRanges.size();
        visibilityReport_.scaleAnnotations += tile.layoutRanges.size();
        if (!probe) return;
        const auto& chart = *active_[chartIndex]->chart;
        for (const auto& range : tile.layoutRanges) {
            if (visibilityFindings_.size() >= 16) break;
            const VisibleTile draw{&tile, shift, range.firstVertex, range.vertexCount, {}, {}, chartIndex};
            explain(chart, range, draw, assessment(range.visibility, visibilityKey(chart, range)), tile.maxMetersPerPixel);
        }
        if (tile.layoutRanges.empty() && visibilityFindings_.size() < 16) {
            Bounds pixels;
            for (const double x : {tile.bounds.west, tile.bounds.east}) {
                for (const double y : {tile.bounds.south, tile.bounds.north}) {
                    const auto p = logicalPixelAtProjected(view, basis, {}, {x + shift, y});
                    pixels.include({p.x, -p.y});
                }
            }
            inspectAnnotation(chart, LayoutKind::none, pixels, VisibilityCause::scale, tile.maxMetersPerPixel);
        }
    });

    reliefAreaCount_ = visible_.size();
    optionalPriority.clear();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto& entry = candidates[i];
        if (entry.visibility.feature && isPointSymbol(entry.kind) && !entry.visibility.dependentGeometry) {
            bodies.try_emplace(anchoredFeature(entry, entry.visibility.feature), i);
        }
    }
    const auto bodyAt = [&](const ScreenAnnotation& entry, std::uint64_t feature) -> std::optional<std::size_t> {
        const auto it = bodies.find(anchoredFeature(entry, feature));
        if (it == bodies.end()) return {};
        return it->second;
    };
    const auto parentOf = [&](const ScreenAnnotation& entry, std::uint64_t feature) -> std::optional<std::size_t> {
        if (!feature) return {};
        if (const auto exact = bodyAt(entry, feature)) return exact;
        // Sectors and linked annotations may have an anchor displaced from
        // their parent. Keep that fallback separate from self-ownership.
        constexpr auto first = -std::numeric_limits<double>::infinity();
        const auto it = bodies.lower_bound({entry.chartIndex, entry.shift, feature, first, first});
        if (it == bodies.end()) return {};
        const auto& [chart, shift, id, x, y] = it->first;
        if (chart != entry.chartIndex || shift != entry.shift || id != feature) return {};
        return it->second;
    };
    const auto ownerOf = [&](std::size_t index) -> std::optional<std::size_t> {
        const auto& entry = candidates[index];
        auto owner = index;
        // Encoded references can be cyclic or incomplete. Ignore unresolved
        // optional dependencies and cap traversal of malformed chains.
        for (unsigned hop = 0; hop < 8; ++hop) {
            const auto& node = candidates[owner];
            const auto id = node.visibility.parent;
            const auto parent = id && id != node.visibility.feature ? parentOf(node, id)
                : bodyAt(node, node.visibility.feature);
            if (parent && *parent == owner) return owner;
            if (!parent) return entry.visibility.parent ? std::nullopt : std::optional{index};
            owner = *parent;
        }
        return {};
    };
    const auto offscreenController = [&](const ScreenAnnotation& entry) {
        const auto* controller = entry.controller;
        if (!controller || controller->visibility.feature != entry.visibility.parent) return false;
        const Point anchor{controller->anchor.x + entry.shift, controller->anchor.y};
        if (!std::isfinite(anchor.x) || !std::isfinite(anchor.y)) return false;
        if (footprint.intersects({anchor.x, anchor.y, anchor.x, anchor.y}, 0)) return false;
        if (coveredByHigherChart(entry.chartIndex, anchor, footprint.bounds())) return false;
        const auto& chart = *active_[entry.chartIndex]->chart;
        const auto eligible = [&](const VisibilityMetadata& symbol) {
            if (world && groundMpp > 2'000 && !symbol.mandatory &&
                symbol.category != VisibilityClass::majorGeographic) return false;
            const bool retained = recentlyVisible_.contains(visibilityKey(chart, symbol.feature, LayoutKind::aid)) ||
                recentlyVisible_.contains(visibilityKey(chart, symbol.feature, LayoutKind::symbol));
            return !evaluateVisibility(symbol, groundMpp, settings, retained).rejected;
        };
        const auto& primary = controller->visibility;
        if (primary.parent && primary.parent != primary.feature) {
            const auto support = parentOf(entry, primary.parent);
            if (support) {
                const auto owner = ownerOf(*support);
                if (!owner || !candidates[*owner].position) return false;
            } else if (controller->support.feature != primary.parent || !eligible(controller->support)) {
                return false;
            }
        }
        return eligible(primary);
    };

    for (std::size_t i = 0; i < candidates.size(); ++i) {
        auto& entry = candidates[i];
        if (entry.hazardDepth) {
            if (const auto body = bodyAt(entry, entry.visibility.feature)) {
                entry.association = *body + 1;
            }
        }
        if (!isPointSymbol(entry.kind)) continue;
        const auto owner = ownerOf(i);
        if (!owner && !entry.visibility.mandatory) {
            entry.obsolete = true;
            if (probe) inspectAnnotation(*active_[entry.chartIndex]->chart, entry.kind, entry.pixels,
                                         VisibilityCause::hiddenParent);
            continue;
        }
        if (!owner || *owner == i) continue;
        entry.association = *owner + 1;
        auto& body = candidates[*owner];
        body.pixels.merge(entry.pixels);
        body.compactable &= entry.compactable && body.anchor == entry.anchor;
        if (body.detail == SymbolAtlas::PointDetail::none) body.detail = entry.detail;
        body.priority = std::max(body.priority, entry.priority);
        body.visibility.mandatory |= entry.visibility.mandatory;
    }

    if (hazardGeneralization > 0) {
        using enum SymbolAtlas::PointDetail;
        std::size_t required = 0;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto& entry = candidates[i];
            const bool requiredMark = entry.visibility.mandatory &&
                (entry.visibility.category == VisibilityClass::hazard || entry.detail != none);
            if (!(requiredMark || entry.detail == shoreline) || !entry.compactable || entry.obsolete ||
                entry.association != i + 1 || !entry.pixels.intersects(screen)) continue;
            ordered.push_back(i);
            required += requiredMark;
        }
        if (required > 1) {
            // Reserve unscaled footprints for every marker before sizing
            // any of them so both sides of an overlap get the same treatment.
            screenLayout_.reset(screen);
            for (const auto i : ordered) {
                if (candidates[i].visibility.mandatory) screenLayout_.reserve(candidates[i].pixels, i + 1);
            }
        }
        const double maximumReduction = settings.mode == DeclutterMode::overview ? 0.42 : 0.38;
        for (const auto i : ordered) {
            auto& entry = candidates[i];
            const auto overlap = required > 1 && entry.visibility.mandatory
                ? screenLayout_.overlapFraction(entry.pixels, i + 1) : 0.0;
            const auto reduction = std::max(entry.detail == shoreline ? 0.22 : 0.0,
                                            std::min(overlap, maximumReduction));
            if (reduction == 0) continue;
            const auto origin = annotationPixel({}, entry.anchor, view, basis);
            // A required marker anchored beyond the screen can still have a
            // visible edge. Leave that edge at its original size.
            if (!screen.contains({origin.x, origin.y, origin.x, origin.y})) continue;
            entry.glyphScale = static_cast<float>(1 - hazardGeneralization * reduction);
            const auto scale = entry.glyphScale;
            auto& box = entry.pixels;
            box = {std::lerp(origin.x, box.west, scale), std::lerp(origin.y, box.south, scale),
                   std::lerp(origin.x, box.east, scale), std::lerp(origin.y, box.north, scale)};
        }
        ordered.clear();
    }

    soundingGrid_.reset(view.metersPerPixel, soundingSpacingPixels(groundMpp, settings));
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto& entry = candidates[i];
        if (entry.kind == LayoutKind::sounding && !entry.visibility.mandatory && entry.pixels.intersects(screen)) {
            soundingGrid_.consider(entry.anchor, entry.rank, entry.stable, i, entry.visibility.isolatedSounding);
        }
        if (!entry.obsolete) ordered.push_back(i);
    }
    std::ranges::sort(ordered, {}, [&](std::size_t index) {
        const auto& candidate = candidates[index];
        const bool dependent = candidate.association != index + 1 || candidate.visibility.dependentGeometry ||
            (!isPointSymbol(candidate.kind) && candidate.visibility.parent != 0);
        return std::tuple{dependent, priorityRank(candidate)};
    });

    screenLayout_.reset(screen, chartLayoutObstacles_);
    for (const auto i : ordered) {
        auto& entry = candidates[i];
        const auto inspect = [&](VisibilityCause cause) {
            if (probe) inspectAnnotation(*active_[entry.chartIndex]->chart, entry.kind, entry.pixels, cause);
        };
        if (isPointSymbol(entry.kind) && entry.association != i + 1) {
            const auto& owner = candidates[entry.association - 1];
            entry.position = owner.position;
            entry.glyphScale = owner.glyphScale;
            continue;
        }
        if (entry.hazardDepth && entry.association != i + 1) {
            const auto& body = candidates[entry.association - 1];
            if (body.obsolete || !candidates[body.association - 1].position) {
                inspect(VisibilityCause::hiddenParent);
                continue;
            }
            entry.association = body.association;
        } else if (entry.visibility.parent && !isPointSymbol(entry.kind)) {
            const auto parent = parentOf(entry, entry.visibility.parent);
            const auto owner = parent ? ownerOf(*parent) : std::nullopt;
            if (owner && candidates[*owner].position) {
                entry.association = *owner + 1;
            } else if (!entry.visibility.mandatory && (owner || !offscreenController(entry))) {
                inspect(VisibilityCause::hiddenParent);
                continue;
            }
        }
        if (entry.visibility.dependentGeometry || entry.kind == LayoutKind::geometry) {
            if (entry.pixels.intersects(screen)) entry.position = Point{};
            continue;
        }
        if (!entry.pixels.intersects(screen)) {
            // An otherwise eligible light just outside the screen can still
            // own an on-screen sector. Its glyph reserves no screen space.
            if (isPointSymbol(entry.kind)) entry.position = Point{};
            continue;
        }
        if (entry.kind == LayoutKind::sounding && !entry.visibility.mandatory &&
            !soundingGrid_.selected(entry.anchor, i)) {
            ++visibilityReport_.soundingDensityRejected;
            inspect(VisibilityCause::soundingDensity);
            continue;
        }
        auto placementBounds = entry.pixels;
        if (!entry.visibility.mandatory && isPointSymbol(entry.kind) &&
            (entry.visibility.category == VisibilityClass::hazard || entry.detail != SymbolAtlas::PointDetail::none)) {
            const auto gap = (entry.detail == SymbolAtlas::PointDetail::none ? 3 : 6) * hazardGeneralization;
            placementBounds = {placementBounds.west - gap, placementBounds.south - gap,
                               placementBounds.east + gap, placementBounds.north + gap};
        }
        entry.position = screenLayout_.place(placementBounds, entry.movable, entry.visibility.mandatory,
                                             entry.association, isPointSymbol(entry.kind));
        if (!entry.position) {
            ++visibilityReport_.collidingAnnotations;
            inspect(VisibilityCause::collision);
        } else if (entry.glyphScale < 1) {
            if (entry.detail == SymbolAtlas::PointDetail::shoreline) ++visibilityReport_.compactedShorelinePoints;
            else ++visibilityReport_.compactedHazards;
        }
    }
    if (reordered) std::ranges::sort(draws, {}, &AnnotationDraw::sequence);
    const auto accepted = [&](const AnnotationDraw& item) {
        if (item.annotation == noAnnotation) return false;
        const auto& entry = candidates[item.annotation];
        return entry.position && entry.pixels.intersects(screen);
    };
    if (chartGeometry) {
        // Merge accepted world geometry back into the chart traversal. Higher
        // coverage fills still mask lower rays and sectors they cross.
        const std::span background(visible_);
        std::size_t first = 0;
        const auto appendBackground = [&](std::size_t end) {
            const auto batch = background.subspan(first, end - first);
            paint.insert(paint.end(), batch.begin(), batch.end());
            first = end;
        };
        for (const auto& item : draws) {
            if (item.paintBefore == noAnnotation || !accepted(item)) continue;
            appendBackground(item.paintBefore);
            paint.push_back(item.draw);
        }
        if (!paint.empty()) {
            appendBackground(background.size());
            visible_.swap(paint);
        }
    }
    for (auto& item : draws) {
        if (!accepted(item)) continue;
        const auto& entry = candidates[item.annotation];
        if (item.paintBefore == noAnnotation) {
            item.draw.layoutOffset = *entry.position;
            item.draw.glyphScale = entry.glyphScale;
            visible_.push_back(item.draw);
        }
        ++visibilityReport_.renderedAnnotations;
        visibilityReport_.mandatoryAnnotations += entry.visibility.mandatory;
        if (visibleHistory_.size() < maxOptionalAnnotations && entry.visibility.feature) {
            visibleHistory_.insert(entry.stable);
        }
    }
    recentlyVisible_.swap(visibleHistory_);
    if (options_.profile) {
        visibilityReport_.annotationLayoutMilliseconds = millis(Clock::now() - start);
        profile_.annotationLayout += visibilityReport_.annotationLayoutMilliseconds;
    }
}

void Renderer::Impl::selectTiles(View view, int width, int height) {
    if (selectedView_ && selectedWidth_ == width && selectedHeight_ == height && *selectedView_ == view) return;
    selectedView_ = view;
    presentedGeometryDirty_ = true;
    selectedWidth_ = width;
    selectedHeight_ = height;
    visible_.clear();
    visibilityReport_ = {};
    visibilityFindings_.clear();
    const ViewFootprint footprint(view, {static_cast<double>(width), static_cast<double>(height)}, chartSymbolMarginPixels);
    if (display_.shows(ChartLayer::coastline)) {
        const std::array base{&coastline_};
        forEachVisibleTile(base, footprint, [&](std::size_t, const Tile& tile, double shift) {
            visible_.push_back({&tile, shift, 0, static_cast<std::uint32_t>(tile.vertices.size()), {}});
        });
    }
    coastlineTileCount_ = visible_.size();
    if (!display_.showsNautical()) {
        // Skip the entire portrayal, including mandatory annotations and
        // geographic names. This also keeps hidden features out of picking.
        reliefAreaCount_ = coastlineTileCount_;
        visibilityProbe_.reset();
        return;
    }
    for (const auto* chart : active_) {
        visibilityReport_.dateFeatures += chart->chart->rejected.date;
        visibilityReport_.categoryFeatures += chart->chart->rejected.category;
    }
    const Bounds screen{-width * 0.5, -height * 0.5, width * 0.5, height * 0.5};
    const bool terrainView = showsRelief(view, width, height);
    selectChartAnnotations(footprint, viewBasis(view), screen, terrainView && !shadesChart(view),
                           showsWorldOverview(view, width, height) && display_.visibility.mode != DeclutterMode::full,
                           !terrainView || view.relief.showLabels);
    visibilityProbe_.reset();
}

void Renderer::Impl::prepareGeometry(Frame& frame, std::vector<RasterTextureKey>& inactiveRasters) {
    uploads_.clear();
    uploadBytes_ = 0;
    visibilityReport_.resourceLimitedTiles = 0;
    blockedChartGeometryTerrain_.reset();
    blockedChartGeometryHeadroom_.reset();
    chartGeometryLimit_ = ChartGeometryLimit::none;
    // Mark existing pages first so trimming cannot remove one needed later this frame.
    for (auto& draw : visible_) {
        const bool hadGeometry = draw.geometry.page != nullptr;
        draw.geometry = {};
        const auto entry = resident_.find(draw.tile);
        presentedGeometryDirty_ |= hadGeometry != (entry != resident_.end());
        if (entry != resident_.end()) {
            draw.geometry = entry->second;
            draw.geometry.page->lastUse = serial_;
        }
    }
    releaseUnusedPages();
    for (auto& draw : visible_) {
        while (!draw.geometry.page) {
            const auto existing = resident_.find(draw.tile);
            try {
                draw.geometry = existing == resident_.end() ? uploadTile(*draw.tile, frame) : existing->second;
                presentedGeometryDirty_ = true;
            } catch (const GpuBudgetExceeded&) {
                if (draw.chartIndex && reclaimTerrain(TerrainReclaim::detail)) continue;
                if (reclaimRasterTextureBudget(inactiveRasters)) continue;
                if (draw.chartIndex && reclaimBasemapGeometry()) continue;
                if (draw.chartIndex && reclaimTerrain(TerrainReclaim::fallback)) continue;
                if (draw.chartIndex && !blockedChartGeometryTerrain_) blockedChartGeometryTerrain_ = pendingTerrainFence();
                if (draw.chartIndex) {
                    const auto limit = draw.tile->layer == ChartLayer::coverage ? ChartGeometryLimit::coverage :
                        ChartGeometryLimit::other;
                    chartGeometryLimit_ = std::max(chartGeometryLimit_, limit);
                }
                ++visibilityReport_.resourceLimitedTiles;
                break;
            }
        }
    }
    releaseUnusedPages();
    if (options_.resources && chartGeometryLimit_ != ChartGeometryLimit::none) {
        blockedChartGeometryHeadroom_ = gpuUploadHeadroom();
    }
}

void Renderer::Impl::selectBasemap(View view, int width, int height) {
    if (basemapSelectedView_ == view && basemapSelectedWidth_ == width && basemapSelectedHeight_ == height) return;
    basemapSelectedView_ = view;
    basemapSelectedWidth_ = width;
    basemapSelectedHeight_ = height;
    basemapVisible_.clear();
    basemapGroups_.clear();
    const ViewFootprint footprint(view, {static_cast<double>(width), static_cast<double>(height)});
    for (const auto& group : basemap_.pages) {
        const auto before = basemapVisible_.size();
        for (const auto shift : footprint.shifts(group.geometry->bounds)) {
            if (!footprint.intersects(group.geometry->bounds, shift)) continue;
            for (const auto& tile : group.geometry->tiles) {
                if (!display_.shows(tile.layer) || !footprint.intersects(tile.bounds, shift)) continue;
                basemapVisible_.push_back({&tile, shift, 0, static_cast<std::uint32_t>(tile.vertices.size()), {}});
            }
        }
        if (basemapVisible_.size() != before) {
            basemapGroups_.push_back({basemapVisible_.size(), group.geometry.get(), group.target});
        }
    }
}

void Renderer::Impl::prepareBasemap(Frame& frame, View view, int width, int height) {
    selectBasemap(view, width, height);
    basemapDraws_.clear();
    supersededBasemapPages_.clear();
    presentedBasemapPages_.clear();
    basemapReadyToPresent_ = basemap_.targetComplete;
    visibilityReport_.resourceLimitedBasemapPages = 0;
    visibilityReport_.visibleBasemapPages = 0;
    blockedBasemapUpload_.reset();
    if (!basemapVisible_.empty() && basemapPalette_ != requestedBasemapPalette_) {
        setBasemapPalette(requestedBasemapPalette_);
        if (!basemapTexture_) {
            basemapReadyToPresent_ = false;
            visibilityReport_.basemapGpuBytes = cachedBasemapBytes_;
            visibilityReport_.resourceLimitedBasemapPages = basemapGroups_.size();
            if (options_.resources) blockedBasemapUpload_ = {gpuUploadHeadroom(), completedSerial_, serial_};
            return;
        }
    }
    VkDeviceSize reusableBytes = std::numeric_limits<VkDeviceSize>::max();
    // Pin already resident pages before attempting any missing buffers.
    for (auto& draw : basemapVisible_) {
        draw.geometry = {};
        if (const auto entry = resident_.find(draw.tile); entry != resident_.end()) {
            draw.geometry = entry->second;
            draw.geometry.page->lastUse = serial_;
        }
    }
    std::size_t first = 0;
    const bool transitioning = display_.shows(ChartLayer::basemapWater) &&
        std::ranges::any_of(basemapGroups_, [](const auto& group) { return !group.target; });
    std::vector<Bounds> coverage;
    for (const auto& batch : basemapGroups_) {
        auto draws = std::span{basemapVisible_}.subspan(first, batch.end - first);
        first = batch.end;
        bool complete = true;
        for (auto& draw : draws) {
            if (draw.geometry.page) continue;
            try {
                const auto existing = resident_.find(draw.tile);
                draw.geometry = existing == resident_.end() ? uploadTile(*draw.tile, frame, true) : existing->second;
            } catch (const GpuBudgetExceeded&) {
                reusableBytes = std::min<VkDeviceSize>(reusableBytes, draw.tile->vertices.size() * sizeof(Vertex));
                complete = false;
                break;
            }
        }
        if (complete) {
            basemapDraws_.insert(basemapDraws_.end(), draws.begin(), draws.end());
            presentedBasemapPages_.push_back(batch.geometry);
            ++visibilityReport_.visibleBasemapPages;
            if (transitioning && batch.target) {
                for (const auto& draw : draws) {
                    if (draw.tile->layer != ChartLayer::basemapWater) continue;
                    auto bounds = draw.tile->bounds;
                    bounds.west += draw.shift;
                    bounds.east += draw.shift;
                    coverage.push_back(bounds);
                }
            }
        } else {
            if (batch.target) basemapReadyToPresent_ = false;
            ++visibilityReport_.resourceLimitedBasemapPages;
        }
    }
    if (!basemapReadyToPresent_ && !coverage.empty()) {
        const ViewFootprint footprint(view, {static_cast<double>(width), static_cast<double>(height)});
        const auto intersectionArea = [](Bounds a, Bounds b) {
            return std::max(0.0, std::min(a.east, b.east) - std::max(a.west, b.west)) *
                std::max(0.0, std::min(a.north, b.north) - std::max(a.south, b.south));
        };
        for (const auto& batch : basemapGroups_) {
            if (batch.target) continue;
            const auto bounds = batch.geometry->bounds;
            const auto viewport = footprint.bounds();
            const bool replaced = std::ranges::all_of(footprint.shifts(bounds), [&](double shift) {
                if (!footprint.intersects(bounds, shift)) return true;
                const Bounds visible{std::max(viewport.west, bounds.west + shift), std::max(viewport.south, bounds.south),
                    std::min(viewport.east, bounds.east + shift), std::min(viewport.north, bounds.north)};
                auto area = intersectionArea(visible, visible);
                // The target's disjoint opaque water partitions cover old land
                // only where all their geometry could actually be submitted.
                const double tolerance = area * 1e-12;
                for (const auto target : coverage) area -= intersectionArea(visible, target);
                return area <= tolerance;
            });
            if (replaced) supersededBasemapPages_.push_back(batch.geometry);
        }
    }
    visibilityReport_.basemapGpuBytes = cachedBasemapBytes_;
    const bool palettePending = !basemapVisible_.empty() && basemapPalette_ != requestedBasemapPalette_;
    if (palettePending) basemapReadyToPresent_ = false;
    if (options_.resources && (visibilityReport_.resourceLimitedBasemapPages || palettePending)) {
        blockedBasemapUpload_ = {gpuUploadHeadroom(), completedSerial_, serial_, reusableBytes};
    }
}

PresentedPick Renderer::Impl::pick(Point pixel, double tolerance, PixelSpace space) const {
    PresentedPick result;
    if (!hasPresentedView_ || !std::isfinite(pixel.x) || !std::isfinite(pixel.y) ||
        !std::isfinite(tolerance) || tolerance < 0) return result;
    tolerance = std::min(tolerance, 32.0);
    const auto& frame = presentedView_;
    const ChartCoordinates coordinates(frame.camera, frame.logical, frame.framebuffer);
    const auto logical = space == PixelSpace::framebuffer ? coordinates.framebufferToLogical(pixel) : pixel;
    if (logical.x < 0 || logical.x >= frame.logical.x || logical.y < 0 || logical.y >= frame.logical.y) return result;
    const auto projected = coordinates.projectedAtScreen(logical);
    result.chartPlane = toGeographic(projected);
    result.overlays = pickOverlays(logical, tolerance);
    if (frame.raster) {
        const auto bounds = *frame.raster;
        const auto point = nearestWorldCopy(projected, bounds.center().x);
        if (bounds.west <= point.x && point.x <= bounds.east &&
            bounds.south <= point.y && point.y <= bounds.north) {
            if (!frame.rasterAlpha) {
                result.truncated = true;
                return result;
            }
            result.rasterCoversChart = frame.rasterAlpha->sample(
                (point.x - bounds.west) / (bounds.east - bounds.west),
                (bounds.north - point.y) / (bounds.north - bounds.south)) >= 255;
        }
        if (result.rasterCoversChart) return result;
    }

    constexpr std::size_t limit = 64;
    const Point centered{logical.x - frame.logical.x * 0.5, frame.logical.y * 0.5 - logical.y};
    const auto basis = viewBasis(frame.camera);
    auto probeView = frame.camera;
    probeView.center = projected;
    std::vector<std::optional<bool>> pointVisible(frame.charts.size());
    const auto fillAt = [](const VisibleTile& fill, Point point) {
        if (fill.tile->order != coverageTileOrder) return false;
        const auto& tile = *fill.tile;
        const Point local{point.x - tile.origin.x - fill.shift, point.y - tile.origin.y};
        const Point unshifted{point.x - fill.shift, point.y};
        if (unshifted.x < tile.bounds.west || unshifted.x > tile.bounds.east ||
            unshifted.y < tile.bounds.south || unshifted.y > tile.bounds.north) return false;
        const auto end = fill.firstVertex + fill.vertexCount;
        for (auto vertex = fill.firstVertex; vertex < end; vertex += 3) {
            const auto* triangle = tile.vertices.data() + vertex;
            const std::array<Point, 3> corners{{{triangle[0].x, triangle[0].y},
                {triangle[1].x, triangle[1].y}, {triangle[2].x, triangle[2].y}}};
            if (triangleDistance(corners, triangle, local, 0, nullptr) == 0) return true;
        }
        return false;
    };
    const auto covered = [&](std::size_t index, Point point) {
        if (!coverageContains(*frame.charts[index], point)) return true;
        return std::ranges::any_of(frame.tiles, [&](const VisibleTile& fill) {
            return *fill.chartIndex > index && fillAt(fill, point);
        });
    };
    for (std::size_t i = frame.tiles.size(); i > 0; --i) {
        const auto& draw = frame.tiles[i - 1];
        if (draw.tile->featureRanges.empty()) continue;
        const auto index = *draw.chartIndex;
        const auto& chart = *frame.charts[index];
        if (!chart.generation) continue;
        const auto& tile = *draw.tile;
        const ViewFootprint nearProbe(probeView, {0, 0}, tolerance + chartSymbolMarginPixels +
            std::max(std::abs(draw.layoutOffset.x), std::abs(draw.layoutOffset.y)));
        if (!nearProbe.intersects(tile.bounds, draw.shift)) continue;
        const auto origin = Point{tile.origin.x + draw.shift, tile.origin.y};
        const bool upright = frame.relief && i > frame.reliefAreaCount;
        const auto at = [&](const Vertex& vertex) {
            const auto p = annotationPixel(vertex, origin, frame.camera, basis, upright, draw.glyphScale);
            return Point{p.x + draw.layoutOffset.x, p.y + draw.layoutOffset.y};
        };
        const auto anchor = [&](const Vertex& vertex) { return Point{origin.x + vertex.x, origin.y + vertex.y}; };
        const auto drawEnd = draw.firstVertex + draw.vertexCount;
        const auto begin = std::ranges::lower_bound(tile.featureRanges, draw.firstVertex + 1, {},
            [](const FeatureRange& range) { return range.firstVertex + range.vertexCount; });
        auto range = std::ranges::lower_bound(begin, tile.featureRanges.end(), drawEnd, {}, &FeatureRange::firstVertex);
        while (range != begin) {
            --range;
            const auto first = std::max(range->firstVertex, draw.firstVertex);
            const auto end = std::min(range->firstVertex + range->vertexCount, drawEnd);
            double best = std::numeric_limits<double>::infinity();
            Point position = projected;
            for (auto vertex = end; vertex > first && best > 0;) {
                vertex -= 3;
                const auto* triangle = tile.vertices.data() + vertex;
                if (triangle[0].u >= 0 && !frame.atlasAlpha) result.truncated = true;
                const auto distance = triangleDistance({at(triangle[0]), at(triangle[1]), at(triangle[2])},
                    triangle, centered, tolerance, frame.atlasAlpha.get());
                if (distance >= best) continue;
                const bool anchored = triangle[0].x == triangle[1].x && triangle[0].x == triangle[2].x &&
                    triangle[0].y == triangle[1].y && triangle[0].y == triangle[2].y;
                if (anchored) {
                    if (covered(index, anchor(triangle[0]))) continue;
                } else {
                    if (!pointVisible[index]) pointVisible[index] = !covered(index, projected);
                    if (!*pointVisible[index]) continue;
                }
                best = distance;
                position = anchored ? anchor(triangle[0]) : projected;
            }
            if (!std::isfinite(best)) continue;
            const auto ordinal = static_cast<std::size_t>(range->record - 1);
            std::optional<SoundingPick> sounding;
            if (tile.layer == ChartLayer::soundings) {
                sounding = SoundingPick{toGeographic(anchor(tile.vertices[range->firstVertex])),
                    std::isfinite(range->soundingDepth) ? std::optional<double>{range->soundingDepth} : std::nullopt};
            }
            const auto alreadyPicked = [&](const ChartFeaturePick& hit) {
                return hit.generation == chart.generation && hit.ordinal == ordinal && hit.sounding == sounding;
            };
            if (std::ranges::any_of(result.chartFeatures, alreadyPicked)) continue;
            if (result.chartFeatures.size() == limit) {
                result.truncated = true;
                return result;
            }
            result.chartFeatures.push_back({chart.generation, ordinal, sounding, best, toGeographic(position)});
        }
    }
    const Bounds pickPoint{projected.x, projected.y, projected.x, projected.y};
    if (result.chartFeatures.empty() && !frame.chartRasters.empty() &&
        (!frame.chartRasterClip || frame.chartRasterClip->contains(pickPoint)) &&
        std::ranges::none_of(frame.tiles, [&](const VisibleTile& fill) { return fillAt(fill, projected); })) {
        for (const auto& draw : frame.chartRasters | std::views::reverse) {
            const auto& raster = draw.tile ? draw.tile->raster : draw.chart->rasterPage->raster;
            const auto bounds = draw.bounds;
            const auto point = nearestWorldCopy(projected, bounds.center().x);
            if (point.x < bounds.west || point.x > bounds.east || point.y < bounds.south || point.y > bounds.north) continue;
            const auto uv = rasterCoordinates(raster.bounds, point);
            const auto alpha = sampledAlpha({raster.width, raster.height}, uv.x, uv.y,
                [&](std::size_t index) { return raster.rgba[4 * index + 3]; });
            if (alpha <= 0) continue;
            result.rasterChart = draw.chart;
            break;
        }
    }
    return result;
}

ResidentTile Renderer::Impl::uploadTile(const Tile& tile, Frame& frame, bool basemap) {
    if (tile.vertices.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("Cached chart tile exceeds Vulkan's draw count limit");
    }
    const VkDeviceSize size = tile.vertices.size() * sizeof(Vertex);
    const auto available = std::ranges::find_if(pages_ | std::views::reverse,
        [basemap](const auto& page) { return page->basemap == basemap; });
    Page* page = available == pages_.rend() ? nullptr : available->get();
    if (!page || page->geometry.capacity - page->used < size ||
        (page->used + size) / sizeof(Vertex) > std::numeric_limits<std::uint32_t>::max()) {
        page = recyclePage(size, false, basemap);
    }
    const auto priority = basemap ? Priority::basemapUpgrade : Priority::visibleChart;
    if (!page) {
        const auto capacity = std::max(basemap ? basemapBufferBytes : pageBytes, size);
        if (basemap) {
            const auto limit = basemapBufferLimit();
            if (capacity > limit - std::min(limit, cachedBasemapBytes_)) throw GpuBudgetExceeded{};
        }
        auto next = std::make_unique<Page>();
        next->basemap = basemap;
        try {
            createBuffer(next->geometry, capacity, BufferPurpose::geometry, priority);
        } catch (const GpuBudgetExceeded&) {
            page = recyclePage(size, true, basemap);
            if (!page) throw;
        }
        if (!page) {
            cachedBytes_ += next->geometry.capacity;
            if (basemap) cachedBasemapBytes_ += next->geometry.capacity;
            page = pages_.emplace_back(std::move(next)).get();
        }
    }
    if (page->geometry.mapped) {
        std::memcpy(page->geometry.mapped + page->used, tile.vertices.data(), size);
    } else {
        const auto required = uploadBytes_ + size;
        if (frame.staging.capacity < required) {
            const VkDeviceSize capacity = ((required - 1) / pageBytes + 1) * pageBytes;
            createBuffer(frame.staging, capacity, BufferPurpose::upload, priority);
        }
        uploads_.push_back({page, tile.vertices, {uploadBytes_, page->used, size}});
        uploadBytes_ += size;
    }
    const ResidentTile geometry{page, static_cast<std::uint32_t>(page->used / sizeof(Vertex)),
                                static_cast<std::uint32_t>(page->tiles.size())};
    page->used += size;
    page->lastUse = serial_;
    page->tiles.push_back(&tile);
    resident_.emplace(&tile, geometry);
    if (!basemap) {
        ++geometryActivity_.chartUploads;
        if (options_.profile) profile_.vectorUploadBytes += size;
    }
    return geometry;
}

VkDeviceSize Renderer::Impl::basemapBufferLimit() const {
    const auto budget = options_.resources ? options_.resources->snapshot().budget : ResourceBudgets{};
    return std::min<VkDeviceSize>(budget.gpuBytes / 4, (budget.sharedBytes ? 32 : 64) * mebibyte);
}

Page* Renderer::Impl::recyclePage(VkDeviceSize size, bool atLimit, bool basemap) {
    // At the cache budget, refill the least recently drawn page that the GPU
    // has finished with, instead of freeing one page and allocating another.
    const auto limit = basemap ? basemapBufferLimit() : options_.cacheMiB * mebibyte;
    const auto used = basemap ? cachedBasemapBytes_ : cachedBytes_ - cachedBasemapBytes_;
    if (!atLimit && std::max(basemap ? basemapBufferBytes : pageBytes, size) <= limit - std::min(limit, used)) {
        return nullptr;
    }
    const auto oldest = std::ranges::min_element(pages_, {}, [&](const auto& page) {
        return page->basemap == basemap && page->lastUse <= completedSerial_ && page->geometry.capacity >= size
            ? page->lastUse : std::numeric_limits<std::uint64_t>::max();
    });
    if (oldest == pages_.end() || (*oldest)->basemap != basemap || (*oldest)->lastUse > completedSerial_ ||
        (*oldest)->geometry.capacity < size) {
        return nullptr;
    }
    for (const Tile* tile : (*oldest)->tiles) {
        resident_.erase(tile);
    }
    (*oldest)->tiles.clear();
    (*oldest)->used = 0;
    // New tiles append to the last page.
    std::rotate(oldest, std::next(oldest), pages_.end());
    return pages_.back().get();
}

bool Renderer::Impl::reclaimBasemapGeometry() {
    const auto oldest = std::ranges::min_element(pages_, {}, [this](const auto& page) {
        return page->basemap && page->lastUse < serial_ ? page->lastUse : std::numeric_limits<std::uint64_t>::max();
    });
    if (oldest == pages_.end() || !(*oldest)->basemap || (*oldest)->lastUse >= serial_) return false;
    const auto* page = oldest->get();
    if (page->lastUse > completedSerial_ && !waitForSubmittedFrame(page->lastUse)) return false;

    // Chart and overlay admission comes before prepareBasemap. Any page with
    // work already recorded for the new submission is excluded above.
    for (const Tile* tile : page->tiles) resident_.erase(tile);
    for (auto& draw : basemapVisible_) {
        if (draw.geometry.page == page) draw.geometry = {};
    }
    std::erase_if(basemapDraws_, [page](const auto& draw) { return draw.geometry.page == page; });
    freePage(*page);
    pages_.erase(oldest);
    return true;
}

void Renderer::Impl::freePage(const Page& page) {
    cachedBytes_ -= page.geometry.capacity;
    if (page.basemap) cachedBasemapBytes_ -= page.geometry.capacity;
}

void Renderer::Impl::releaseEmptyPages() {
    // Graphics fence signal operations also cover earlier submissions to that queue.
    std::erase_if(pages_, [this](const auto& page) {
        if (page->tiles.empty() && page->lastUse <= completedSerial_) {
            freePage(*page);
            return true;
        }
        return false;
    });
}

bool Renderer::Impl::releaseUnusedPages(bool reclaimOne) {
    const auto before = cachedBytes_;
    releaseEmptyPages();
    // The current viewport can exceed the budget, in which case visible pages are kept.
    while ((reclaimOne && cachedBytes_ == before) || cachedBytes_ - cachedBasemapBytes_ > options_.cacheMiB * mebibyte) {
        const auto oldest = std::ranges::min_element(pages_, {}, [](const auto& page) {
            return page->basemap ? std::numeric_limits<std::uint64_t>::max() : page->lastUse;
        });
        if (oldest == pages_.end() || (*oldest)->basemap || (*oldest)->lastUse > completedSerial_) {
            break;
        }
        for (const Tile* tile : (*oldest)->tiles) {
            resident_.erase(tile);
        }
        freePage(**oldest);
        pages_.erase(oldest);
    }
    return cachedBytes_ < before;
}

void Renderer::Impl::recordUploads(Frame& frame) {
    if (uploads_.empty()) {
        return;
    }
    Page* activePage{};
    VkBufferCopy activeCopy{};
    const auto copyToPage = [&] {
        if (activePage) {
            vkCmdCopyBuffer(frame.commands, frame.staging.buffer, activePage->geometry.buffer, 1, &activeCopy);
        }
    };
    for (const auto& upload : uploads_) {
        std::memcpy(frame.staging.mapped + upload.copy.srcOffset, upload.vertices.data(), upload.copy.size);
        if (activePage == upload.page) {
            activeCopy.size += upload.copy.size;
        } else {
            copyToPage();
            activePage = upload.page;
            activeCopy = upload.copy;
        }
    }
    copyToPage();
    auto barrier = vkInfo<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    vkCmdPipelineBarrier(frame.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
}

void Renderer::Impl::releaseCompletedTextures() {
    if (terrain_trace::enabled()) {
        for (auto& frame : frames_) {
            if (frame.serial > completedSerial_) continue;
            for (const auto id : frame.profiledTerrainUploads) {
                terrain_trace::duration("gpu_upload_completion_observed", frame.terrainSubmitted, id,
                                        static_cast<std::int64_t>(frame.serial));
            }
            frame.profiledTerrainUploads.clear();
        }
    }
    std::erase_if(retiredTextures_, [this](const auto& texture) { return texture->lastUse <= completedSerial_; });
    for (auto* texture : {symbolTexture_.get(), basemapTexture_.get(), activeRaster_.get()}) {
        if (texture && texture->uploadSerial != 0 && texture->uploadSerial <= completedSerial_) {
            texture->staging.reset();
        }
    }
    for (const auto& [image, texture] : overlayTextures_) {
        if (texture->uploadSerial != 0 && texture->uploadSerial <= completedSerial_) texture->staging.reset();
    }
    for (const auto& [chart, texture] : chartRasterTextures_) {
        if (texture->uploadSerial != 0 && texture->uploadSerial <= completedSerial_) texture->staging.reset();
    }
    for (const auto& [id, entry] : terrain_) {
        for (auto* texture : {entry.texture.get(), entry.previous ? entry.previous->texture.get() : nullptr}) {
            if (texture && texture->uploadSerial != 0 && texture->uploadSerial <= completedSerial_) {
                texture->staging.reset();
            }
        }
    }
}

bool Renderer::Impl::waitForSubmittedFrame(std::uint64_t lastUse) {
    if (lastUse <= completedSerial_ || lastUse >= serial_) return false;
    const Frame* pending{};
    for (const auto& frame : frames_) {
        if (frame.serial >= lastUse && frame.serial < serial_ &&
            (!pending || frame.serial < pending->serial)) pending = &frame;
    }
    if (!pending) return false;
    check(vkWaitForFences(device_, 1, &pending->ready, VK_TRUE, waitForever),
          "Vulkan resource retirement frame wait");
    completedSerial_ = std::max(completedSerial_, pending->serial);
    releaseCompletedTextures();
    return true;
}

bool Renderer::Impl::waitForRetiredTextures() {
    std::uint64_t lastUse{};
    for (const auto& texture : retiredTextures_) lastUse = std::max(lastUse, texture->lastUse);
    return waitForSubmittedFrame(lastUse);
}

void Renderer::Impl::uploadTexture(VkCommandBuffer commands, Texture& texture, VkPipelineStageFlags sampling) const {
    auto barrier = vkInfo<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = texture.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {texture.extent.width, texture.extent.height, 1};
    vkCmdCopyBufferToImage(commands, texture.staging.buffer, texture.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, sampling,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);

    texture.uploadSerial = serial_;
}

void Renderer::Impl::uploadRaster(VkCommandBuffer commands) {
    if (!pendingRaster_) {
        return;
    }
    uploadTexture(commands, *pendingRaster_);
    if (activeRaster_) {
        retiredTextures_.push_back(std::move(activeRaster_));
    }
    activeRaster_ = std::move(pendingRaster_);
}

std::optional<Bounds> Renderer::Impl::chartRasterClip(View view) const {
    if (!chartRasterViewport_ || !chartRasterViewport_->sameProjection(view)) return {};
    auto bounds = chartRasterViewport_->bounds;
    const auto center = bounds.center();
    const auto shift = nearestWorldCopy(center, view.center.x).x - center.x;
    bounds.west += shift;
    bounds.east += shift;
    return bounds;
}

ChartRasterSelection Renderer::Impl::selectChartRasters(View view, int width, int height) {
    chartRasterDraws_.clear();
    ChartRasterSelection selection;
    std::unordered_set<RasterTextureKey> visible;
    const bool showRasters = !display_.inspecting() && (shadesChart(view) || !showsRelief(view, width, height)) &&
        !showsWorldOverview(view, width, height);
    if (showRasters) {
        const ViewFootprint footprint(view, {static_cast<double>(width), static_cast<double>(height)});
        const auto clip = chartRasterClip(view);
        const auto inView = [&](Bounds bounds) {
            return std::ranges::any_of(footprint.shifts(bounds), [&](double shift) {
                return footprint.intersects(bounds, shift) && (!clip || clip->intersects(
                    {bounds.west + shift, bounds.south, bounds.east + shift, bounds.north}));
            });
        };
        for (const auto* entry : active_) {
            if (!entry->chart->rasterPage) continue;
            const auto& page = *entry->chart->rasterPage;
            ChartRasterSelection::Sheet sheet;
            const auto add = [&](ChartRasterDraw draw) {
                const auto bounds = draw.bounds();
                if (!bounds.valid() || bounds.west == bounds.east || bounds.south == bounds.north ||
                    !draw.raster().bounds.contains(bounds) || !inView(bounds)) return;
                visible.insert(draw.key());
                sheet.requested.push_back(std::move(draw));
            };
            if (page.tiles.empty()) {
                if (!page.raster.rgba.empty()) add({entry->chart, {}});
            } else {
                for (const auto& tile : page.tiles) {
                    if (tile && !tile->raster.rgba.empty()) add({entry->chart, tile});
                }
            }
            if (sheet.requested.empty()) continue;

            // Protect only previously displayed coverage that may be needed if
            // a replacement from the same immutable source cannot be uploaded.
            const auto& generation = entry->chart->generation;
            std::vector<Bounds> uploadNeeded;
            if (generation) {
                for (const auto& draw : sheet.requested) {
                    const auto texture = chartRasterTextures_.find(draw.key());
                    if (texture == chartRasterTextures_.end() || texture->second->rasterSourceExpired()) {
                        uploadNeeded.push_back(draw.bounds());
                    }
                }
            }
            if (!uploadNeeded.empty()) {
                for (const auto& prior : presentedView_.chartRasters) {
                    if (prior.chart->id() != entry->chart->id() || !prior.chart->generation ||
                        prior.chart->generation->version() != generation->version() || !inView(prior.bounds)) continue;
                    ChartRasterDraw draw{prior.chart.get(), prior.tile ?
                        std::shared_ptr<const ChartRasterTile>{prior.chart, prior.tile} : nullptr,
                        nullptr, prior.chart, prior.bounds};
                    const auto key = draw.key();
                    const auto texture = chartRasterTextures_.find(key);
                    if (texture == chartRasterTextures_.end() ||
                        std::ranges::any_of(sheet.requested, [&](const auto& requested) { return requested.key() == key; }) ||
                        !std::ranges::any_of(uploadNeeded, [&](const auto& bounds) {
                            const auto overlap = rasterOverlap(prior.bounds, bounds);
                            return overlap && inView(*overlap);
                        })) continue;
                    draw.texture = texture->second.get();
                    visible.insert(key);
                    sheet.retained.push_back(std::move(draw));
                }
            }
            selection.sheets.push_back(std::move(sheet));
        }
    }

    const auto bytes = [](const Texture& texture) {
        return std::max<VkDeviceSize>(texture.reservation.bytes(),
            static_cast<VkDeviceSize>(texture.extent.width) * texture.extent.height * 4);
    };
    VkDeviceSize inactiveBytes{};
    for (auto item = chartRasterTextures_.begin(); item != chartRasterTextures_.end();) {
        const bool tile = std::holds_alternative<const ChartRasterTile*>(item->first);
        // A stale address must never reuse another tile's pixels. The weak
        // owner also lets the CPU evict inactive tiles without a GPU pin.
        const bool needed = visible.contains(item->first);
        if (item->second->rasterSourceExpired() || (!tile && !needed)) {
            item = retireChartRasterTexture(item);
            continue;
        }
        if (!needed) {
            selection.inactive.push_back(item->first);
            inactiveBytes += bytes(*item->second);
        }
        ++item;
    }
    std::ranges::sort(selection.inactive, std::greater{}, [&](const RasterTextureKey& key) {
        return chartRasterTextures_.at(key)->lastUse;
    });
    const auto budget = showRasters ? inactiveRasterTileBytes : 0;
    while (inactiveBytes > budget) {
        const auto item = chartRasterTextures_.find(selection.inactive.back());
        inactiveBytes -= bytes(*item->second);
        retireChartRasterTexture(item);
        selection.inactive.pop_back();
    }
    return selection;
}

RasterTextureCache::iterator Renderer::Impl::retireChartRasterTexture(RasterTextureCache::iterator item) {
    if (item->second->lastUse > completedSerial_) retiredTextures_.push_back(std::move(item->second));
    return chartRasterTextures_.erase(item);
}

bool Renderer::Impl::reclaimRasterTextureBudget(std::vector<RasterTextureKey>& inactive) {
    // Free already-retired allocations before discarding another reusable tile.
    if (waitForRetiredTextures()) return true;
    if (inactive.empty()) return false;
    retireChartRasterTexture(chartRasterTextures_.find(inactive.back()));
    inactive.pop_back();
    return true;
}

void Renderer::Impl::prepareChartRasters(ChartRasterSelection& selection) {
    visibilityReport_.resourceLimitedRasterPages = 0;
    visibilityReport_.retainedRasterDraws = 0;
    blockedChartRasterHeadroom_.reset();
    blockedChartRasterTerrain_.reset();

    // Admit the raster pages higher in the plan first. Paint in the original order.
    const auto prepare = [&](const ChartRasterDraw& draw) -> Texture* {
        const auto key = draw.key();
        const auto existing = chartRasterTextures_.find(key);
        if (existing != chartRasterTextures_.end()) return existing->second.get();
        const auto& raster = draw.raster();
        for (;;) {
            try {
                auto texture = createTexture({raster.width, raster.height}, raster.rgba, nullptr, Priority::visibleChart);
                texture->bounds = raster.bounds;
                if (draw.tile) texture->rasterSource.emplace(draw.tile);
                else if (const auto owner = chartOwners_.find(draw.chart); owner != chartOwners_.end()) {
                    texture->rasterSource.emplace(owner->second);
                }
                return chartRasterTextures_.emplace(key, std::move(texture)).first->second.get();
            } catch (const GpuBudgetExceeded&) {
                if (reclaimTerrain(TerrainReclaim::detail)) continue;
                if (reclaimRasterTextureBudget(selection.inactive)) continue;
                if (reclaimBasemapGeometry()) continue;
                if (reclaimTerrain(TerrainReclaim::fallback)) continue;
                if (!blockedChartRasterTerrain_) blockedChartRasterTerrain_ = pendingTerrainFence();
                ++visibilityReport_.resourceLimitedRasterPages;
                return nullptr;
            }
        }
    };
    for (auto& sheet : selection.sheets | std::views::reverse) {
        std::vector<Bounds> missing;
        for (auto& draw : sheet.requested | std::views::reverse) {
            draw.texture = prepare(draw);
            if (draw.texture) chartRasterDraws_.push_back(std::move(draw));
            else missing.push_back(draw.bounds());
        }
        for (const auto& draw : sheet.retained | std::views::reverse) {
            for (const auto& gap : missing) {
                if (const auto overlap = rasterOverlap(draw.bounds(), gap)) {
                    auto& retained = chartRasterDraws_.emplace_back(draw);
                    retained.retainedBounds = overlap;
                    ++visibilityReport_.retainedRasterDraws;
                }
            }
        }
    }
    if (options_.resources && visibilityReport_.resourceLimitedRasterPages) {
        blockedChartRasterHeadroom_ = gpuUploadHeadroom();
    }
    std::ranges::reverse(chartRasterDraws_);
    if (!chartRasterDraws_.empty() && !rasterPipeline_) createDrawPipeline(format_, DrawPass::raster, rasterPipeline_);
}

bool Renderer::Impl::chartGeometryUploadMayRetry() {
    if (!chartGeometryUploadPending()) return false;
    if (pollCompletedFrames()) {
        releaseCompletedTextures();
        releaseEmptyPages();
    }
    return (blockedChartGeometryHeadroom_ && gpuUploadHeadroom() > *blockedChartGeometryHeadroom_) ||
           (blockedChartGeometryTerrain_ && *blockedChartGeometryTerrain_ <= completedSerial_);
}

bool Renderer::Impl::chartRasterUploadMayRetry() {
    if (!blockedChartRasterHeadroom_) return false;
    if (pollCompletedFrames()) releaseCompletedTextures();
    return gpuUploadHeadroom() > *blockedChartRasterHeadroom_ ||
           (blockedChartRasterTerrain_ && *blockedChartRasterTerrain_ <= completedSerial_);
}

bool Renderer::Impl::basemapUploadMayRetry() {
    if (!blockedBasemapUpload_) return false;
    const auto previous = completedSerial_;
    for (const auto& frame : frames_) {
        if (frame.serial <= completedSerial_) continue;
        const auto status = vkGetFenceStatus(device_, frame.ready);
        if (status == VK_NOT_READY) continue;
        check(status, "Vulkan basemap retirement frame status");
        completedSerial_ = frame.serial;
    }
    if (completedSerial_ != previous) {
        releaseCompletedTextures();
        releaseEmptyPages();
    }
    const auto [headroom, completed, frame, reusableBytes] = *blockedBasemapUpload_;
    return gpuUploadHeadroom() > headroom ||
        std::ranges::any_of(pages_, [&](const auto& page) {
            return page->basemap && page->geometry.capacity >= reusableBytes && page->lastUse > completed &&
                page->lastUse <= completedSerial_ && page->lastUse < frame;
        });
}

void Renderer::Impl::uploadChartRasters(VkCommandBuffer commands) {
    for (const auto& draw : chartRasterDraws_) {
        auto* texture = draw.texture;
        if (texture->uploadSerial == 0) {
            uploadTexture(commands, *texture);
            ++geometryActivity_.chartRasterUploads;
            geometryActivity_.chartRasterUploadBytes += static_cast<std::uint64_t>(texture->extent.width) *
                texture->extent.height * 4;
        }
        texture->lastUse = serial_;
    }
}

std::size_t Renderer::Impl::recordRaster(VkCommandBuffer commands, const Texture& texture, Bounds bounds, View view,
                                         ViewBasis basis, int width, int height, std::optional<Bounds> clip) const {
    if (!bounds.valid() || bounds.west == bounds.east || bounds.south == bounds.north) return 0;
    const auto footprint = viewportBounds(view, {static_cast<double>(width), static_cast<double>(height)});
    const double scaleX = 2.0 / (width * view.metersPerPixel);
    const double scaleY = -2.0 / (height * view.metersPerPixel);
    const double nearest = std::round((view.center.x - bounds.center().x) / worldWidth);
    std::size_t draws{};
    for (int copy = -1; copy <= 1; ++copy) {
        const double shift = (nearest + copy) * worldWidth;
        if (!Bounds{bounds.west + shift, bounds.south, bounds.east + shift, bounds.north}.intersects(footprint)) {
            continue;
        }
        auto draw = bounds;
        if (clip) {
            draw = {std::max(draw.west, clip->west - shift), std::max(draw.south, clip->south),
                    std::min(draw.east, clip->east - shift), std::min(draw.north, clip->north)};
            if (draw.west >= draw.east || draw.south >= draw.north) continue;
        }
        if (draws == 0) {
            vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, rasterLayout_,
                                    0, 1, &texture.descriptor, 0, nullptr);
        }
        const auto corner = [&](double x, double y) {
            const Point delta{x + (shift - view.center.x), y - view.center.y};
            return std::array{static_cast<float>(dot(delta, basis.horizontal) * scaleX),
                              static_cast<float>(dot(delta, basis.vertical) * scaleY)};
        };
        const auto start = rasterCoordinates(texture.bounds, {draw.west, draw.north});
        const auto end = rasterCoordinates(texture.bounds, {draw.east, draw.south});
        const RasterTransform transform{{corner(draw.west, draw.north), corner(draw.east, draw.north),
                                         corner(draw.west, draw.south), corner(draw.east, draw.south)},
                                        {static_cast<float>(start.x), static_cast<float>(start.y)},
                                        {static_cast<float>(end.x), static_cast<float>(end.y)}};
        vkCmdPushConstants(commands, rasterLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
        vkCmdDraw(commands, 4, 1, 0, 0);
        ++draws;
    }
    return draws;
}

std::size_t Renderer::Impl::recordOverlays(const Frame& frame, int width, int height) const {
    const auto objects = overlays_.draws();
    if (objects.empty() || !frame.overlayVertices.buffer || frame.overlayGeneration != overlayGeneration_) return 0;
    const auto commands = frame.commands;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    constexpr VkDeviceSize offset{};
    vkCmdBindVertexBuffers(commands, 0, 1, &frame.overlayVertices.buffer, &offset);
    // Geometry is projected to SDL pixels by ChartCoordinates. The flag
    // tells the shader that these colors are literal rather than ENC tokens.
    constexpr unsigned literalColors = 2;
    ChartTransform transform{{-1, -1}, {2.0F / width, 2.0F / height}, {2.0F / width, 2.0F / height},
                                   {1, 0}, {0, 1}, 1, 0, literalColors, 0, {}};
    Point translation{std::numeric_limits<double>::infinity(), 0};
    const Texture* bound = nullptr;
    std::size_t calls{};
    for (std::size_t i = 0; i < objects.size();) {
        const auto& object = objects[i++];
        const auto start = overlayVertexStart(frame, object);
        if (!start) continue;
        const auto* texture = symbolTexture_.get();
        if (object.image) {
            const auto found = overlayTextures_.find(object.image.get());
            if (found == overlayTextures_.end()) continue;
            texture = found->second.get();
        }
        if (texture != bound) {
            vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                    0, 1, &texture->descriptor, 0, nullptr);
            bound = texture;
        }
        if (object.translation != translation) {
            translation = object.translation;
            transform.layoutOffset = {static_cast<float>(translation.x), static_cast<float>(translation.y)};
            vkCmdPushConstants(commands, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
        }
        auto count = object.vertexCount;
        while (i < objects.size() && objects[i].image == object.image &&
               objects[i].translation == translation && overlayVertexStart(frame, objects[i]) == *start + count) {
            count += objects[i++].vertexCount;
        }
        vkCmdDraw(commands, count, 1, *start, 0);
        ++calls;
    }
    return calls;
}

std::size_t Renderer::Impl::recordChart(const Frame& frame, std::uint32_t image, View view,
                                        int width, int height) {
    const auto commands = frame.commands;
    const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;
    const bool hasDepth = depthFormat_ != VK_FORMAT_UNDEFINED;
    std::array<VkClearValue, 3> clear{};
    clear[0].color = {{clearChannel(background_ & 0xffU, format_),
                       clearChannel((background_ >> 8) & 0xffU, format_),
                       clearChannel((background_ >> 16) & 0xffU, format_), 1.0F}};
    if (hasDepth) clear[multisampled ? 2 : 1].depthStencil = {1.0F, 0};
    auto render = vkInfo<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    render.renderPass = renderPass_;
    render.framebuffer = images_[image].framebuffer;
    render.renderArea = {{0, 0}, extent_};
    render.clearValueCount = hasDepth ? 2U + multisampled : 1U;
    render.pClearValues = clear.data();
    vkCmdBeginRenderPass(commands, &render, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0, 0, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0, 1};
    vkCmdSetViewport(commands, 0, 1, &viewport);
    vkCmdSetScissor(commands, 0, 1, &render.renderArea);

    const auto basis = viewBasis(view);
    const auto native = std::span<const VisibleTile>{visible_};
    const auto coastline = native.first(coastlineTileCount_);
    std::size_t draws{};
    const bool shaded = shadesChart(view) && showsRelief(view, width, height) && !visibleTerrain_.empty();
    if (showsRelief(view, width, height) && !shadesChart(view)) {
        draws += recordRelief(commands, view, basis, width, height, coastline,
                              native.subspan(coastlineTileCount_, reliefAreaCount_ - coastlineTileCount_));
        draws += recordNative(commands, view, basis, width, height, native.subspan(reliefAreaCount_), true);
    } else {
        auto chartTiles = native;
        if (!chartRasterDraws_.empty() || !basemapDraws_.empty()) {
            draws += recordBackground(commands, view, basis, width, height, coastline, false);
            chartTiles = native.subspan(coastlineTileCount_);
        }
        if (!chartRasterDraws_.empty()) {
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, rasterPipeline_);
            const auto clip = chartRasterClip(view);
            for (const auto& draw : chartRasterDraws_) {
                draws += recordRaster(commands, *draw.texture, draw.bounds(), view, basis, width, height, clip);
            }
        }
        const auto nativeFills = shaded ? reliefAreaCount_ - (native.size() - chartTiles.size()) : chartTiles.size();
        draws += recordNative(commands, view, basis, width, height, chartTiles.first(nativeFills));
        if (activeRaster_ && !display_.inspecting() && !showsWorldOverview(view, width, height)) {
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, rasterPipeline_);
            draws += recordRaster(commands, *activeRaster_, activeRaster_->bounds, view, basis, width, height);
        }
        if (shaded) {
            draws += recordTerrain(commands, view, basis, width, height);
            if (!activeRaster_) draws += recordNative(commands, view, basis, width, height, chartTiles.subspan(nativeFills));
        }
    }
    const auto overlayDraws = recordOverlays(frame, width, height);
    geometryActivity_.overlayDrawCalls += overlayDraws;
    draws += overlayDraws;
    vkCmdEndRenderPass(commands);
    return draws;
}

std::size_t Renderer::Impl::recordBackground(VkCommandBuffer commands, View view, ViewBasis basis,
                                            int width, int height, std::span<const VisibleTile> coastline,
                                            bool reliefFill) const {
    // Each OSM page starts with opaque water. Its land then replaces the
    // older representation only within the newly available page footprint.
    const bool coversView = basemapReadyToPresent_ && !basemapDraws_.empty() &&
        display_.shows(ChartLayer::basemapWater);
    const auto fallback = coversView ? 0 : recordNative(commands, view, basis, width, height, coastline, false, reliefFill);
    return fallback +
        recordNative(commands, view, basis, width, height, basemapDraws_, false, reliefFill, basemapTexture_.get());
}

std::size_t Renderer::Impl::recordNative(VkCommandBuffer commands, View view, ViewBasis basis, int width, int height,
                                        std::span<const VisibleTile> draws, bool uprightOffsets, bool reliefFill,
                                        const Texture* palette, bool protectDepth) const {
    if (draws.empty()) return 0;
    const auto pipeline = protectDepth ? reliefChartFillPipeline_ : reliefFill ? reliefFillPipeline_ : pipeline_;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline ? pipeline : pipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                            0, 1, &(palette ? palette : symbolTexture_.get())->descriptor, 0, nullptr);
    const double scaleX = 2.0 / (width * view.metersPerPixel);
    const double scaleY = -2.0 / (height * view.metersPerPixel);
    const auto oriented = view.rotation != 0.0 || view.tilt != 0.0 ? 1U : 0U;
    const VkDeviceSize bufferOffset{};
    const Page* boundPage{};
    std::size_t drawCount{};
    for (std::size_t index = 0; index < draws.size();) {
        const auto& draw = draws[index++];
        if (!draw.geometry.page) continue;
        const auto firstVertex = draw.geometry.firstVertex + draw.firstVertex;
        auto count = draw.vertexCount;
        // Contiguous tiles with identical transforms can share a draw without changing paint order.
        while (index < draws.size()) {
            const auto& next = draws[index];
            if (next.geometry.page != draw.geometry.page || next.shift != draw.shift ||
                next.tile->origin.x != draw.tile->origin.x || next.tile->origin.y != draw.tile->origin.y ||
                next.layoutOffset != draw.layoutOffset || next.glyphScale != draw.glyphScale ||
                next.geometry.firstVertex + next.firstVertex != firstVertex + count) {
                break;
            }
            count += next.vertexCount;
            ++index;
        }
        if (boundPage != draw.geometry.page) {
            boundPage = draw.geometry.page;
            vkCmdBindVertexBuffers(commands, 0, 1, &boundPage->geometry.buffer, &bufferOffset);
        }
        const Point delta{draw.tile->origin.x + draw.shift - view.center.x,
                          draw.tile->origin.y - view.center.y};
        ChartTransform transform{{
            static_cast<float>(dot(delta, basis.horizontal) * scaleX),
            static_cast<float>(dot(delta, basis.vertical) * scaleY)},
            {static_cast<float>(scaleX), static_cast<float>(scaleY)},
            {2.0F / static_cast<float>(width), -2.0F / static_cast<float>(height)},
            {static_cast<float>(basis.horizontal.x), static_cast<float>(basis.horizontal.y)},
            {static_cast<float>(basis.vertical.x), static_cast<float>(basis.vertical.y)},
            static_cast<float>(1.0 / view.metersPerPixel), oriented, uprightOffsets ? 1U : 0U,
            reliefFill ? (palette ? 2U : 1U) : 0U,
            {static_cast<float>(draw.layoutOffset.x), static_cast<float>(draw.layoutOffset.y)}, draw.glyphScale};
        vkCmdPushConstants(commands, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
        vkCmdDraw(commands, count, 1, firstVertex, 0);
        ++drawCount;
    }
    return drawCount;
}

void Renderer::Impl::recordPresentation(VkCommandBuffer commands, VkImage image, bool capture) const {
    auto layout = vkInfo<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    layout.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    layout.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    layout.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    layout.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    layout.image = image;
    layout.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkPipelineStageFlags sourceStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkPipelineStageFlags releaseStages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    auto host = vkInfo<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
    if (capture) {
        layout.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        layout.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(commands, sourceStage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &layout);

        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {extent_.width, extent_.height, 1};
        vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               snapshotBuffer_.buffer, 1, &copy);

        sourceStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        releaseStages |= VK_PIPELINE_STAGE_HOST_BIT;
        layout.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        layout.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        host.buffer = snapshotBuffer_.buffer;
        host.size = VK_WHOLE_SIZE;
    }

    layout.dstAccessMask = 0;
    layout.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(commands, sourceStage, releaseStages, 0,
                         0, nullptr, capture ? 1 : 0, capture ? &host : nullptr, 1, &layout);
}

void Renderer::Impl::completeSnapshot(const Frame& frame, View view, int width, int height) {
    check(vkWaitForFences(device_, 1, &frame.ready, VK_TRUE, waitForever), "Vulkan snapshot fence wait");
    Raster snapshot{
        viewportBounds(view, {static_cast<double>(width), static_cast<double>(height)}),
        extent_.width, extent_.height, {}};
    snapshot.rgba.resize(static_cast<std::size_t>(extent_.width) * extent_.height * 4);
    std::memcpy(snapshot.rgba.data(), snapshotBuffer_.mapped, snapshot.rgba.size());
    if (bgraFormat(format_)) {
        for (std::size_t index = 0; index < snapshot.rgba.size(); index += 4) {
            std::swap(snapshot.rgba[index], snapshot.rgba[index + 2]);
        }
    }
    snapshot_ = std::move(snapshot);
    snapshotRequested_ = false;
}

void Renderer::Impl::readGpuTime(std::size_t index) {
    auto& frame = frames_[index];
    if (!frame.gpuTimePending) return;
    std::array<std::uint64_t, 2> values{};
    if (vkGetQueryPoolResults(device_, timestamps_, static_cast<std::uint32_t>(2 * index), 2,
                              sizeof(values), values.data(), sizeof(values[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        const auto mask = std::numeric_limits<std::uint64_t>::max() >> (64 - timestampBits_);
        const auto gpu = ((values[1] - values[0]) & mask) * deviceProperties_.limits.timestampPeriod / 1.0e6;
        frame.gpuTimePending = false;
        profile_.gpu += gpu;
        profile_.slowestGpu = std::max(profile_.slowestGpu, gpu);
        sampleFrameTime(profile_.gpuTimes, gpu, profile_.gpuFrames);
        ++profile_.gpuFrames;
        if (frame.profiledTerrainFrame != 0) {
            terrain_trace::record("terrain_gpu_render_us", Clock::now(), {}, {},
                                  std::lround(gpu * 1000.0), frame.profiledTerrainFrame);
        }
    }
}

void Renderer::Impl::printProfile(double idleTime) {
    for (std::size_t i = 0; i < frames_.size(); ++i) readGpuTime(i);
    const auto& p = profile_;
    const double frames = std::max<std::size_t>(1, p.frames);
    std::clog << "Profile: frames=" << p.frames << " avg_draws=" << p.draws / frames
              << " cpu_ms=" << p.cpu / frames << " cpu_max_ms=" << p.slowest << " wait_ms=" << p.wait / frames
              << " tile_ms=" << p.tiles / frames << " record_ms=" << p.record / frames
              << " present_ms=" << p.present / frames << " cpu_p50_ms=" << percentile(p.frameTimes, 0.5)
              << " cpu_p95_ms=" << percentile(p.frameTimes, 0.95)
              << " cpu_p99_ms=" << percentile(p.frameTimes, 0.99)
              << " stalls_over_50ms=" << p.stalls << " cpu_timing_samples=" << p.frameTimes.size();
    if (p.gpuFrames) {
        std::clog << " gpu_render_ms=" << p.gpu / p.gpuFrames << " gpu_p50_ms=" << percentile(p.gpuTimes, 0.5)
                  << " gpu_p95_ms=" << percentile(p.gpuTimes, 0.95)
                  << " gpu_p99_ms=" << percentile(p.gpuTimes, 0.99)
                  << " gpu_max_ms=" << p.slowestGpu << " gpu_timing_samples=" << p.gpuTimes.size();
    }
    std::clog << " avg_terrain_triangles=" << p.terrainTriangles / frames
              << " relief_uploads=" << p.reliefUploads << " relief_upload_mib="
              << static_cast<double>(p.reliefUploadBytes) / mebibyte << " relief_upload_ms=" << p.reliefUpload;
    std::clog << " raster_uploads=" << geometryActivity_.chartRasterUploads
              << " raster_upload_bytes=" << geometryActivity_.chartRasterUploadBytes
              << " vector_upload_bytes=" << p.vectorUploadBytes
              << " annotation_layout_ms=" << p.annotationLayout
              << " annotation_candidates=" << visibilityReport_.annotationCandidates
              << " annotation_scale_rejected=" << visibilityReport_.scaleAnnotations
              << " annotation_semantic_rejected=" << visibilityReport_.semanticAnnotations
              << " annotation_colliding=" << visibilityReport_.collidingAnnotations
              << " annotation_rendered=" << visibilityReport_.renderedAnnotations
              << " annotation_mandatory=" << visibilityReport_.mandatoryAnnotations
              << " annotation_compacted_hazards=" << visibilityReport_.compactedHazards
              << " annotation_compacted_shoreline_points=" << visibilityReport_.compactedShorelinePoints
              << " annotation_sounding_density_rejected=" << visibilityReport_.soundingDensityRejected
              << " annotation_budget_rejected=" << visibilityReport_.limitedAnnotations
              << " geometry_peak_mib=" << static_cast<double>(p.geometry) / mebibyte
              << " basemap_geometry_peak_mib=" << static_cast<double>(p.basemapGeometry) / mebibyte
              << " staging_peak_mib=" << static_cast<double>(p.staging) / mebibyte
              << " msaa_peak_mib=" << static_cast<double>(p.multisample) / mebibyte
              << " device_idle_on_close_ms=" << idleTime << '\n';
}

bool Renderer::Impl::draw(View view) {
    view = presentationView(view, display_);
    const terrain_trace::Scope frameScope("renderer_frame");
    const auto start = Clock::now();
    if (!std::isfinite(view.center.x) || !std::isfinite(view.center.y) ||
        !std::isfinite(view.metersPerPixel) || view.metersPerPixel <= 0 ||
        !std::isfinite(view.rotation) || !std::isfinite(view.tilt)) {
        throw std::invalid_argument("Invalid chart view");
    }
    int width{}, height{};
    SDL_GetWindowSize(window_, &width, &height);
    int drawableWidth{}, drawableHeight{};
    SDL_Vulkan_GetDrawableSize(window_, &drawableWidth, &drawableHeight);
    if (width <= 0 || height <= 0 || drawableWidth <= 0 || drawableHeight <= 0 ||
        (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED)) {
        return false;
    }
    const bool needRelief = showsRelief(view, width, height) && !shadesChart(view);
    if (swapchainDirty_) {
        if (!recreateSwapchain(drawableWidth, drawableHeight)) return false;
    }
    const bool capture = snapshotRequested_;
    if (capture) {
        if (!snapshotSupported_) {
            throw std::runtime_error("Vulkan surface does not support 8-bit sRGB framebuffer snapshots");
        }
        const auto rowBytes = static_cast<VkDeviceSize>(extent_.width) * 4;
        if (extent_.height > std::numeric_limits<std::size_t>::max() / rowBytes) {
            throw std::runtime_error("Vulkan snapshot is too large to read");
        }
        const auto size = rowBytes * extent_.height;
        if (snapshotBuffer_.capacity < size) {
            createBuffer(snapshotBuffer_, size, BufferPurpose::readback);
        }
    }
    auto& frame = frames_[frameIndex_];
    {
        const terrain_trace::Scope fenceWait("vulkan_frame_fence_wait");
        check(vkWaitForFences(device_, 1, &frame.ready, VK_TRUE, waitForever), "Vulkan frame fence wait");
    }
    if (options_.profile) readGpuTime(frameIndex_);
    completedSerial_ = std::max(completedSerial_, frame.serial);
    releaseCompletedTextures();
    std::uint32_t index{};
    const auto acquireStart = terrain_trace::now();
    const auto acquired = vkAcquireNextImageKHR(device_, swapchain_, waitForever, frame.imageAvailable,
                                                VK_NULL_HANDLE, &index);
    terrain_trace::duration("vulkan_image_acquire_wait", acquireStart);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
        resize();
        return false;
    }
    if (acquired != VK_SUBOPTIMAL_KHR) {
        check(acquired, "Vulkan swapchain image acquisition");
    }
    ++serial_;
    const auto acquiredAt = Clock::now();
    const Point drawable{static_cast<double>(drawableWidth), static_cast<double>(drawableHeight)};
    projectOverlays(view, width, height, drawable);
    selectTiles(view, width, height);
    auto chartRasters = selectChartRasters(view, width, height);
    prepareGeometry(frame, chartRasters.inactive);
    prepareOverlays(frame);
    prepareChartRasters(chartRasters);
    prepareBasemap(frame, view, width, height);
    const bool terrainWasEmpty = visibleTerrain_.empty();
    visibilityReport_.resourceLimitedRelief = prepareTerrain(view, width, height);
    const bool fillFallbackChanged = needRelief && !protectsNauticalCoverage(view) &&
        terrainWasEmpty != visibleTerrain_.empty() && !active_.empty();
    if (fillFallbackChanged) selectedView_.reset();
    if (!visibleTerrain_.empty()) {
        if (shadesChart(view)) {
            if (!terrainShadePipeline_) createDrawPipeline(format_, DrawPass::terrainShade, terrainShadePipeline_);
        } else {
            if (!terrainPipeline_) createDrawPipeline(format_, DrawPass::terrain, terrainPipeline_);
            if (!reliefFillPipeline_) createDrawPipeline(format_, DrawPass::reliefFill, reliefFillPipeline_);
            if (protectsNauticalCoverage(view) && reliefAreaCount_ > coastlineTileCount_ && !reliefChartFillPipeline_) {
                createDrawPipeline(format_, DrawPass::reliefChartFill, reliefChartFillPipeline_);
            }
        }
    }
    bool reservationsChanged = false;
    if (updateOverlayTerrain(view)) {
        // The first projection reserves space for chart annotations and admits
        // critical overlays before terrain. Now place terrain-anchored overlays
        // against the surface that this frame will actually draw.
        projectOverlays(view, width, height, drawable);
        prepareOverlays(frame);
        reservationsChanged = !selectedView_;
    }
    visibilityReport_.terrainTransitionPending = terrainTransitionPending_ || reservationsChanged || fillFallbackChanged;
    visibilityReport_.terrainAwaitingHierarchy = terrainStartup_ == TerrainStartup::staging;
    visibilityReport_.visibleDraftRelief = std::ranges::count(visibleTerrain_, false, &TerrainDraw::outsideClip);
    visibilityReport_.submittedTerrainTriangles = 0;
    if (view.relief.opacity > 0.0F && (view.relief.showLand || view.relief.showWater)) {
        std::size_t degenerateTrianglesSkipped{};
        for (const auto& draw : visibleTerrain_) {
            if (draw.outsideClip) continue;
            const auto triangles = terrainIndexCount(draw) / 3;
            visibilityReport_.submittedTerrainTriangles += triangles;
            if (draw.parentGrid) degenerateTrianglesSkipped += 3 * triangles;
        }
        if (degenerateTrianglesSkipped != 0) {
            terrain_trace::instant("terrain_degenerate_triangles_skipped", {}, degenerateTrianglesSkipped);
        }
    }
    visibilityReport_.resourceLimitedOverlays = limitedOverlays_.size();
    visibilityReport_.rejectedOverlayUpdates = overlays_.rejectedUpdates();
    terrain_trace::instant("terrain_submitted_triangles", {}, visibilityReport_.submittedTerrainTriangles);
    const auto geometryAt = Clock::now();
    check(vkResetCommandBuffer(frame.commands, 0), "Vulkan command buffer reset");
    auto begin = vkInfo<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(frame.commands, &begin), "Vulkan frame command buffer begin");
    recordUploads(frame);
    if (symbolTexture_->uploadSerial == 0) {
        uploadTexture(frame.commands, *symbolTexture_);
    }
    symbolTexture_->lastUse = serial_;
    if (basemapTexture_ && !basemapDraws_.empty()) {
        if (basemapTexture_->uploadSerial == 0) uploadTexture(frame.commands, *basemapTexture_);
        basemapTexture_->lastUse = serial_;
    }
    uploadRaster(frame.commands);
    if (activeRaster_) {
        activeRaster_->lastUse = serial_;
    }
    uploadChartRasters(frame.commands);
    for (const auto& [id, entry] : terrain_) {
        if (entry.texture->uploadSerial != 0) continue;
        const terrain_trace::Scope record("gpu_upload_record", id);
        uploadTexture(frame.commands, *entry.texture, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT);
        entry.texture->lastUse = serial_;
        if (terrain_trace::enabled()) frame.profiledTerrainUploads.push_back(id);
    }
    for (const auto& draw : visibleTerrain_) {
        for (auto* geometry : {draw.geometry, draw.parent}) {
            geometry->texture->lastUse = serial_;
            if (geometry->previous) geometry->previous->texture->lastUse = serial_;
        }
    }
    if (terrainStartup_ == TerrainStartup::blending) terrain_.at(TerrainTileId{}).texture->lastUse = serial_;
    if (!visibleTerrain_.empty()) terrainIndicesLastUse_ = serial_;
    uploadOverlayImages(frame);
    const auto& image = images_[index];
    const auto firstQuery = static_cast<std::uint32_t>(2 * frameIndex_);
    if (timestamps_) {
        frame.profiledTerrainFrame = terrain_trace::currentFrame;
        vkCmdResetQueryPool(frame.commands, timestamps_, firstQuery, 2);
        vkCmdWriteTimestamp(frame.commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps_, firstQuery);
    }
    const auto draws = recordChart(frame, index, view, width, height);
    if (timestamps_) {
        vkCmdWriteTimestamp(frame.commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps_, firstQuery + 1);
    }
    recordPresentation(frame.commands, image.image, capture);
    check(vkEndCommandBuffer(frame.commands), "Vulkan frame command buffer end");
    check(vkResetFences(device_, 1, &frame.ready), "Vulkan frame fence reset");
    constexpr VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    auto submit = vkInfo<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &frame.imageAvailable;
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &frame.commands;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &image.presentReady;
    {
        const terrain_trace::Scope submission("vulkan_queue_submit");
        check(vkQueueSubmit(graphicsQueue_, 1, &submit, frame.ready), "Vulkan chart submission");
    }
    frame.serial = serial_;
    frame.gpuTimePending = timestamps_ != VK_NULL_HANDLE;
    if (!frame.profiledTerrainUploads.empty()) {
        frame.terrainSubmitted = terrain_trace::now();
        for (const auto id : frame.profiledTerrainUploads) {
            terrain_trace::instant("gpu_upload_submission", id, static_cast<std::int64_t>(serial_));
        }
    }
    frameIndex_ = (frameIndex_ + 1) % frames_.size();
    const auto submittedAt = Clock::now();

    auto present = vkInfo<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &image.presentReady;
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &index;
    const auto presentTraceStart = terrain_trace::now();
    const auto result = vkQueuePresentKHR(presentQueue_, &present);
    terrain_trace::duration("vulkan_queue_present", presentTraceStart);
    const auto presentedAt = Clock::now();
    if (options_.profile) {
        ++profile_.frames;
        profile_.draws += draws;
        profile_.terrainTriangles += visibilityReport_.submittedTerrainTriangles;
        profile_.wait += millis(acquiredAt - start);
        profile_.tiles += millis(geometryAt - acquiredAt);
        profile_.record += millis(submittedAt - geometryAt);
        profile_.present += millis(presentedAt - submittedAt);
        const auto cpu = millis(presentedAt - start);
        profile_.cpu += cpu;
        profile_.slowest = std::max(profile_.slowest, cpu);
        profile_.stalls += cpu > 50.0;
        sampleFrameTime(profile_.frameTimes, cpu, profile_.frames - 1);
        profile_.geometry = std::max(profile_.geometry, cachedBytes_);
        profile_.basemapGeometry = std::max(profile_.basemapGeometry, cachedBasemapBytes_);
        profile_.staging = std::max(profile_.staging, frames_[0].staging.capacity + frames_[1].staging.capacity);
        profile_.multisample = std::max(profile_.multisample, multisampleColor_.bytes);
    }
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        resize();
        return false;
    }
    if (result == VK_SUBOPTIMAL_KHR || acquired == VK_SUBOPTIMAL_KHR) {
        resize();
    }
    if (result != VK_SUBOPTIMAL_KHR) {
        check(result, "Vulkan chart presentation");
    }
    presentedView_.camera = view;
    presentedView_.logical = {static_cast<double>(width), static_cast<double>(height)};
    presentedView_.framebuffer = {static_cast<double>(drawableWidth), static_cast<double>(drawableHeight)};
    presentedView_.relief = needRelief;
    presentedView_.atlasAlpha = symbolTexture_->pickAlpha;
    presentedView_.rasterAlpha.reset();
    presentedView_.raster.reset();
    if (activeRaster_ && !needRelief && !display_.inspecting() && !showsWorldOverview(view, width, height)) {
        presentedView_.raster = activeRaster_->bounds;
        presentedView_.rasterAlpha = activeRaster_->pickAlpha;
    }
    presentedView_.chartRasters.clear();
    presentedView_.chartRasterClip = chartRasterClip(view);
    for (const auto& draw : chartRasterDraws_) {
        if (draw.retainedChart) {
            presentedView_.chartRasters.push_back({draw.retainedChart, draw.tile.get(), draw.bounds()});
        } else if (const auto owner = chartOwners_.find(draw.chart); owner != chartOwners_.end()) {
            presentedView_.chartRasters.push_back({owner->second, draw.tile.get(), draw.bounds()});
        }
    }
    if (presentedGeometryDirty_) {
        presentedView_.charts.resize(active_.size());
        for (std::size_t i = 0; i < active_.size(); ++i) {
            const auto owner = chartOwners_.find(active_[i]->chart);
            presentedView_.charts[i] = owner == chartOwners_.end() ? nullptr : owner->second;
        }
        presentedView_.tiles.clear();
        presentedView_.reliefAreaCount = 0;
        for (std::size_t i = 0; i < visible_.size(); ++i) {
            const auto& draw = visible_[i];
            if (!draw.geometry.page || !draw.chartIndex || !presentedView_.charts[*draw.chartIndex]) continue;
            auto& selected = presentedView_.tiles.emplace_back(draw);
            selected.geometry = {};
            if (i < reliefAreaCount_) ++presentedView_.reliefAreaCount;
        }
        presentedGeometryDirty_ = false;
    }
    presentedTerrainTiles_.clear();
    std::vector<std::shared_ptr<const HeightTile>> surfaced;
    if (view.relief.opacity > 0.0F && (view.relief.showLand || view.relief.showWater)) {
        for (const auto& visible : visibleTerrain_) {
            if (visible.startupBlend) {
                for (auto id = visible.id; id.zoom > 0; id = terrainParent(id)) terrainStartupPresented_.insert(id);
            }
            for (auto* geometry : {visible.geometry, visible.parent}) {
                if (geometry->lastDraw == serial_) continue;
                if (auto source = geometry->source.lock()) surfaced.push_back(std::move(source));
                geometry->lastDraw = serial_;
            }
            if (visible.sourceContributes && !visible.outsideClip) {
                auto& geometry = *visible.geometry;
                PresentedTerrainTile tile{visible.id, {}, {}};
                if (visible.sourceAdmitted) {
                    if (terrain_trace::enabled() && !geometry.admissionReported) {
                        terrain_trace::instant("tile_admission_completed", visible.id, static_cast<std::int64_t>(serial_));
                        geometry.admissionReported = true;
                    }
                    tile.admitted = geometry.previous && visible.replacementPhase < 65535 ?
                        std::weak_ptr<const HeightTile>(geometry.previous->source) : geometry.source;
                }
                if (!geometry.previous || visible.replacementPhase > 0) tile.entering = geometry.source;
                presentedTerrainTiles_.push_back(std::move(tile));
            }
        }
    }
    if (!visibleTerrain_.empty() && terrainStartup_ == TerrainStartup::staging && !terrainStartupTime_) {
        terrainStartupTime_ = Clock::now();
    }
    if (terrainStartup_ == TerrainStartup::blending) terrainStartupPresentedPhase_ = terrainStartupPhase_;
    if (terrainReplacementStart_) terrainReplacementPresentedPhase_ = terrainReplacementPhase_;
    presentedTerrainSources_.swap(surfaced);
    presentedTerrainRootOnly_ = !presentedTerrainTiles_.empty() && terrainCoverage_.size() == 1 &&
        terrainCoverage_.front().id.zoom == 0;
    lastTerrainDraw_ = serial_;
    overlays_.present();
    presentedView_.limitedOverlays = limitedOverlays_;
    hasPresentedView_ = true;
    basemapViewReady_ = basemapReadyToPresent_;
    if (capture) {
        completeSnapshot(frame, view, width, height);
    }
    return true;
}

Renderer::Renderer(SDL_Window* window, RendererOptions options) : impl_(std::make_unique<Impl>(window, options)) {
    impl_->initialize();
}

Renderer::~Renderer() = default;

void Renderer::addChart(const Chart& chart) { impl_->addChart(chart); }

void Renderer::addChart(std::shared_ptr<const Chart> chart) { impl_->addChart(std::move(chart)); }

void Renderer::removeChart(const Chart& chart) { impl_->removeChart(chart); }

void Renderer::setActiveCharts(std::span<const Chart* const> charts,
                               std::optional<ChartRasterViewport> rasterViewport) {
    impl_->setActiveCharts(charts, rasterViewport);
}

void Renderer::setBasemap(const BasemapRenderSet& basemap) { impl_->setBasemap(basemap); }

void Renderer::setBasemapPalette(ChartPalette palette) { impl_->setBasemapPalette(palette); }

void Renderer::setChartDisplay(ChartDisplay display) { impl_->setChartDisplay(display); }

void Renderer::setTerrainTiles(std::vector<std::shared_ptr<const HeightTile>> tiles, std::optional<bool> hierarchyPending) {
    impl_->setTerrainTiles(std::move(tiles), hierarchyPending);
}

void Renderer::setAtlas(const SymbolAtlas& atlas) { impl_->setAtlas(atlas); }

void Renderer::setRaster(const Raster& raster) { impl_->setRaster(raster); }

void Renderer::clearRaster() { impl_->clearRaster(); }

OverlayBatchResult Renderer::applyOverlayBatch(OverlayBatch batch) {
    return impl_->applyOverlayBatch(std::move(batch));
}

std::vector<OverlayHit> Renderer::pickOverlays(Point logicalPixels, double tolerance) const {
    return impl_->pickOverlays(logicalPixels, tolerance);
}

PresentedPick Renderer::pick(Point pixel, double tolerance, PixelSpace space) const {
    return impl_->pick(pixel, tolerance, space);
}

GeometryActivity Renderer::geometryActivity() const { return impl_->geometryActivity(); }

std::span<const OverlayId> Renderer::unavailableOverlays() const { return impl_->unavailableOverlays(); }

void Renderer::setLayoutObstacles(std::span<const Bounds> pixels) { impl_->setLayoutObstacles(pixels); }

VisibilityReport Renderer::visibilityReport() const { return impl_->visibilityReport(); }

RenderResourceCounts Renderer::resourceCounts() const { return impl_->resourceCounts(); }

RenderResourceCounts Renderer::Impl::resourceCounts() const {
    RenderResourceCounts result{
        .terrainTextures = terrain_.size(),
        .retiredTextures = retiredTextures_.size(),
    };
    const auto count = [&result](const auto& texture) {
        if (!texture) return;
        ++result.textures;
        if (texture->descriptor) ++result.textureDescriptorSets;
    };
    for (const auto* texture : {&basemapTexture_, &symbolTexture_, &pendingRaster_, &activeRaster_}) {
        count(*texture);
    }
    for (const auto& [key, texture] : chartRasterTextures_) count(texture);
    for (const auto& [key, texture] : overlayTextures_) count(texture);
    for (const auto& texture : retiredTextures_) count(texture);
    for (const auto& [key, geometry] : terrain_) {
        count(geometry.texture);
        if (geometry.previous) {
            count(geometry.previous->texture);
            ++result.previousTerrainTextures;
        }
    }
    return result;
}

bool Renderer::Impl::presentedTerrainTile(TerrainTileId id, const HeightTile* source, bool includeTransition) const {
    return source && std::ranges::any_of(presentedTerrainTiles_, [&](const auto& draw) {
        return draw.id == id && (draw.admitted.lock().get() == source ||
            (includeTransition && draw.entering.lock().get() == source));
    });
}

bool Renderer::presentedTerrainTile(TerrainTileId id, const HeightTile* source, bool includeTransition) const {
    return impl_->presentedTerrainTile(id, source, includeTransition);
}

void Renderer::inspectVisibility(Point pixel) { impl_->inspectVisibility(pixel); }

std::span<const VisibilityFinding> Renderer::visibilityFindings() const { return impl_->visibilityFindings(); }

bool Renderer::reliefUploadMayRetry() { return impl_->reliefUploadMayRetry(); }
bool Renderer::terrainHierarchyMayAdvance() const { return impl_->terrainHierarchyMayAdvance(); }
bool Renderer::prepareDrawable() { return impl_->prepareDrawable(); }
bool Renderer::chartGeometryUploadPending() const { return impl_->chartGeometryUploadPending(); }
bool Renderer::chartGeometryUploadMayRetry() { return impl_->chartGeometryUploadMayRetry(); }
bool Renderer::chartRasterUploadMayRetry() { return impl_->chartRasterUploadMayRetry(); }
bool Renderer::basemapUploadMayRetry() { return impl_->basemapUploadMayRetry(); }
bool Renderer::basemapViewReady() const { return impl_->basemapViewReady(); }
std::span<const Chart* const> Renderer::supersededBasemapPages() const { return impl_->supersededBasemapPages(); }
std::span<const Chart* const> Renderer::presentedBasemapPages() const { return impl_->presentedBasemapPages(); }

void Renderer::requestSnapshot() { impl_->requestSnapshot(); }

std::optional<Raster> Renderer::takeSnapshot() { return impl_->takeSnapshot(); }

bool Renderer::draw(View view) { return impl_->draw(view); }

void Renderer::resize() { impl_->resize(); }

std::string Renderer::deviceName() const { return impl_->deviceName(); }

} // namespace chart
