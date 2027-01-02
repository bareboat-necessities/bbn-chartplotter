/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"

namespace chart {
namespace {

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

} // namespace

Renderer::Impl::~Impl() {
    if (device_) {
        const auto start = Clock::now();
        if (vkDeviceWaitIdle(device_) == VK_SUCCESS && terrain_trace::enabled()) {
            completedSerial_ = serial_;
            releaseCompletedTextures();
        }
        if (composition_.release) composition_.release(composition_.context, device_);
        if (options_.profile) printProfile(millis(Clock::now() - start));
        vkDestroyQueryPool(device_, timestamps_, nullptr);
        destroyImages();
        PipelineSet active{{}, {}, {}, renderPass_, pipeline_, rasterPipeline_, reliefFillPipeline_,
                           reliefChartFillPipeline_, terrainPipeline_, terrainShadePipeline_, mooringChainPipeline_,
                           nightPipeline_, radarPipeline_};
        destroyPipelines(active);
        for (auto& set : pipelineSets_) destroyPipelines(set);
        vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        vkDestroyPipelineLayout(device_, rasterLayout_, nullptr);
        vkDestroyPipelineLayout(device_, terrainLayout_, nullptr);
        vkDestroyPipelineLayout(device_, mooringChainLayout_, nullptr);
        vkDestroyPipelineLayout(device_, nightLayout_, nullptr);
        vkDestroyPipelineLayout(device_, radarLayout_, nullptr);
        vkDestroyDescriptorPool(device_, radarPool_, nullptr);
        vkDestroyDescriptorSetLayout(device_, radarDescriptors_, nullptr);
        symbolTexture_.reset();
        basemapTexture_.reset();
        pendingRaster_.reset();
        activeRaster_.reset();
        chartRasterTextures_.clear();
        overlays_.textures.clear();
        ui_.textures.clear();
        graticule_.texture.reset();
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
            for (auto& channel : frame.radar) channel.data.reset();
            frame.staging.reset();
            frame.overlays.vertices.reset();
            frame.ui.vertices.reset();
            frame.graticule.vertices.reset();
            vkDestroyFence(device_, frame.ready, nullptr);
            vkDestroySemaphore(device_, frame.imageAvailable, nullptr);
        }
        vkDestroyCommandPool(device_, commandPool_, nullptr);
        idleMemory_.trim(device_, 0);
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
    if (chart.atlas && !symbolAtlasLoaded_ && setAtlas(*chart.atlas) && chart.atlas->basic) basicAtlas_ = chart.atlas;
    charts_.try_emplace(&chart, chartTiles(chart));
}

void Renderer::Impl::addChart(std::shared_ptr<const Chart> chart) {
    if (!chart) return;
    addChart(*chart);
    const auto* reference = chart.get();
    presentedGeometryDirty_ |= chartOwners_.try_emplace(reference, std::move(chart)).second;
}

void Renderer::Impl::setActiveCharts(std::span<const Chart* const> charts) {
    std::vector<const ChartTiles*> active;
    active.reserve(charts.size());
    for (const auto* chart : charts) {
        if (const auto found = charts_.find(chart); found != charts_.end()) active.push_back(&found->second);
    }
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
    const bool changed = std::exchange(requestedBasemapPalette_, palette) != palette;
    if (changed && basicAtlas_) setAtlas(*basicAtlas_);
    if (!symbolAtlasLoaded_ && background_ != noDataColor(palette)) {
        try {
            setBlankAtlas(palette);
        } catch (const GpuBudgetExceeded&) {
            // The current colors remain usable under pressure.
        }
    }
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

void Renderer::Impl::setBlankAtlas(ChartPalette palette) {
    // Without an atlas, palette tokens map to themselves.
    SymbolAtlas blank;
    blank.rgba = {255, 255, 255, 255};
    blank.width = blank.height = 1;
    blank.background = noDataColor(palette);
    auto texture = createTexture({1, 1}, blank.rgba, &blank);
    texture->pickAlpha = makePickAlpha(texture->extent, blank.rgba, options_, ResourceKind::atlas);
    if (symbolTexture_) retiredTextures_.push_back(std::move(symbolTexture_));
    symbolTexture_ = std::move(texture);
    background_ = blank.background;
}

bool Renderer::Impl::setAtlas(const SymbolAtlas& atlas) {
    const auto noData = noDataColor(requestedBasemapPalette_);
    if (atlas.basic && requestedBasemapPalette_ != ChartPalette::day && atlas.background != noData) {
        // Built-in symbols have one set of colors, which are dimmed as they are drawn.
        auto dimmed = atlas;
        dimmed.background = noData;
        return setAtlas(dimmed);
    }
    // Chart geometry holds palette tokens, so a palette change replaces only
    // this texture and its token colors. Resident vertex buffers stay as they are.
    std::unique_ptr<Texture> texture;
    try {
        const VkExtent2D extent{atlas.width, atlas.height};
        if (atlas.opacity.empty()) {
            texture = createTexture(extent, atlas.rgba, &atlas);
            texture->pickAlpha = makePickAlpha(extent, atlas.rgba, options_, ResourceKind::atlas);
        } else {
            texture = createWhiteTexture(extent, atlas);
            texture->pickAlpha = makePickAlpha(extent, atlas.opacity, options_, ResourceKind::atlas, 1);
        }
    } catch (const GpuBudgetExceeded&) {
        std::clog << "Chart symbol atlas exceeds available managed Vulkan memory\n";
        return false;
    }
    retiredTextures_.push_back(std::move(symbolTexture_));
    symbolTexture_ = std::move(texture);
    symbolAtlasLoaded_ = true;
    if (!atlas.basic) basicAtlas_.reset();
    background_ = atlas.background;
    return true;
}

void Renderer::Impl::removeChart(const Chart& chart) {
    const auto registered = charts_.find(&chart);
    if (registered == charts_.end()) return;
    if (std::erase(active_, &registered->second)) rememberRasterPage(chart);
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

Renderer::Renderer(SDL_Window* window, RendererOptions options) : impl_(std::make_unique<Impl>(window, options)) {
    impl_->initialize();
}

Renderer::~Renderer() = default;

void Renderer::addChart(const Chart& chart) { impl_->addChart(chart); }

void Renderer::addChart(std::shared_ptr<const Chart> chart) { impl_->addChart(std::move(chart)); }

void Renderer::removeChart(const Chart& chart) { impl_->removeChart(chart); }

void Renderer::setActiveCharts(std::span<const Chart* const> charts) { impl_->setActiveCharts(charts); }

void Renderer::setBasemap(const BasemapRenderSet& basemap) { impl_->setBasemap(basemap); }

void Renderer::setBasemapPalette(ChartPalette palette) { impl_->setBasemapPalette(palette); }

void Renderer::showOriginalRaster(bool original) { impl_->showOriginalRaster(original); }

void Renderer::setAnnotationLayers(bool text, bool lights) { impl_->setAnnotationLayers(text, lights); }
void Renderer::setChartDisplay(ChartDisplay display) { impl_->setChartDisplay(display); }

void Renderer::setSymbolScale(double scale) { impl_->setSymbolScale(scale); }

void Renderer::setTerrainTiles(std::vector<std::shared_ptr<const HeightTile>> tiles, std::optional<bool> hierarchyPending) {
    impl_->setTerrainTiles(std::move(tiles), hierarchyPending);
}

bool Renderer::setAtlas(const SymbolAtlas& atlas) { return impl_->setAtlas(atlas); }
void Renderer::resetAtlas() { impl_->resetAtlas(); }

void Renderer::setRaster(const Raster& raster) { impl_->setRaster(raster); }

void Renderer::clearRaster() { impl_->clearRaster(); }

OverlayBatchResult Renderer::applyOverlayBatch(OverlayBatch batch) {
    return impl_->applyOverlayBatch(std::move(batch));
}

OverlayBatchResult Renderer::applyUiBatch(OverlayBatch batch) {
    return impl_->applyUiBatch(std::move(batch));
}

void Renderer::setGraticule(std::optional<GraticuleStyle> style) { impl_->setGraticule(style); }
void Renderer::setNightShadow(std::optional<GeoPoint> sun) { impl_->setNightShadow(sun); }

std::span<const OverlayId> Renderer::unavailableUi() const { return impl_->unavailableUi(); }

std::vector<OverlayHit> Renderer::pickOverlays(Point logicalPixels, double tolerance) const {
    return impl_->pickOverlays(logicalPixels, tolerance);
}

PresentedPick Renderer::pick(Point pixel, double tolerance, PixelSpace space) const {
    return impl_->pick(pixel, tolerance, space);
}

GeometryActivity Renderer::geometryActivity() const { return impl_->geometryActivity(); }

std::span<const OverlayId> Renderer::unavailableOverlays() const { return impl_->unavailableOverlays(); }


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
    for (const auto* texture : {&basemapTexture_, &symbolTexture_, &pendingRaster_, &activeRaster_, &graticule_.texture}) {
        count(*texture);
    }
    for (const auto& [key, texture] : chartRasterTextures_) count(texture);
    for (const auto& [key, texture] : overlays_.textures) count(texture);
    for (const auto& [key, texture] : ui_.textures) count(texture);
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

void Renderer::setComposition(const chart_api::chart::vulkan::Composition& value) {impl_->composition_=value;}
void Renderer::setViewport(std::optional<chart_api::chart::Viewport> viewport) {impl_->viewport_=viewport;}
bool Renderer::draw(View view, std::span<chart_api::chart::detail::RadarImage> radar) { return impl_->draw(view, radar); }

void Renderer::resize() { impl_->resize(); }

std::string Renderer::deviceName() const { return impl_->deviceName(); }

} // namespace chart
