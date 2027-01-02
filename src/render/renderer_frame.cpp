/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/daylight.hpp"
#include "render/renderer_impl.hpp"
#include "facade/include/chart_api/chart/layers.hpp"
#include "render/window_scale.hpp"
#include "weather/overlay_ids.hpp"

namespace chart {
namespace {

float clearChannel(unsigned value, VkFormat format) {
    const auto channel = static_cast<float>(value) / 255.0F;
    if (!srgbFormat(format)) {
        return channel;
    }
    return channel <= 0.04045F ? channel / 12.92F : std::pow((channel + 0.055F) / 1.055F, 2.4F);
}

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

} // namespace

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
    for (auto* texture : {symbolTexture_.get(), basemapTexture_.get(), activeRaster_.get(), graticule_.texture.get()}) {
        if (texture && texture->uploadSerial != 0 && texture->uploadSerial <= completedSerial_) {
            texture->staging.reset();
        }
    }
    for (const auto* layer : {&overlays_, &ui_}) {
        for (const auto& [image, texture] : layer->textures) {
            if (texture->uploadSerial != 0 && texture->uploadSerial <= completedSerial_) texture->staging.reset();
        }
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
    const chart_api::chart::vulkan::Frame host{physical_,device_,renderPass_,format_,samples_,commands,extent_,
                                         static_cast<unsigned>(frameIndex_),framesInFlight};
    if (composition_.prepare) composition_.prepare(composition_.context,host);
    vkCmdBeginRenderPass(commands, &render, VK_SUBPASS_CONTENTS_INLINE);
    const auto viewport = chartViewport(0, 1);
    vkCmdSetViewport(commands, 0, 1, &viewport);
    vkCmdSetScissor(commands, 0, 1, &chartArea_);

    const auto basis = viewBasis(view);
    const auto native = std::span<const VisibleTile>{visible_};
    const auto coastline = native.first(coastlineTileCount_);
    std::size_t draws{};
    const bool radar = std::ranges::any_of(frame.radar, [](auto& b) { return b.instances != 0; });
    // Defer the exact annotation spans that would normally have been painted,
    // preserving their order and the relief path's upright offsets.
    std::span<const VisibleTile> deferred;
    bool upright{};
    auto chartPass = [&](std::span<const VisibleTile> tiles, bool vertical = false, bool labels = false) {
        if (!radar) return recordNative(commands, view, basis, width, height, tiles, vertical);
        if (!labels) {
            deferred = tiles;
            upright = vertical;
        }
        auto annotation = [](const VisibleTile& t) {
            return t.chartText || t.lightFigure || t.tile->layer == ChartLayer::symbols ||
                   t.tile->layer == ChartLayer::soundings;
        };
        std::size_t calls{};
        while (!tiles.empty()) {
            const bool front = annotation(tiles.front());
            std::size_t count = 1;
            while (count < tiles.size() && annotation(tiles[count]) == front) ++count;
            if (labels == front)
                calls += recordNative(commands, view, basis, width, height, tiles.first(count), vertical);
            tiles = tiles.subspan(count);
        }
        return calls;
    };
    const bool shaded = shadesChart(view) && showsRelief(view, width, height) && !visibleTerrain_.empty();
    if (showsRelief(view, width, height) && !shadesChart(view)) {
        draws += recordRelief(commands, view, basis, width, height, coastline,
                              native.subspan(coastlineTileCount_, reliefAreaCount_ - coastlineTileCount_));
        draws += recordMooringChains(commands);
        draws += chartPass(native.subspan(reliefAreaCount_), true);
    } else {
        auto chartTiles = native;
        if (!chartRasterDraws_.empty() || !basemapDraws_.empty()) {
            draws += recordBackground(commands, view, basis, width, height, coastline, false);
            chartTiles = native.subspan(coastlineTileCount_);
        }
        constexpr unsigned rasterLayer = 1u << unsigned(chart_api::chart::Layer::rasterCharts);
        if (!chartRasterDraws_.empty()) {
            const auto before = draws;
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, rasterPipeline_);
            for (const auto& draw : chartRasterDraws_) {
                draws += recordRaster(commands, *draw.texture, draw.bounds(), view, basis, width, height,
                                      draw.tile && draw.tile->filtered);
            }
            if (draws > before) visibilityReport_.visibleLayers |= rasterLayer;
        }
        const auto nativeFills = shaded ? reliefAreaCount_ - (native.size() - chartTiles.size()) : chartTiles.size();
        // A NOAA raster overlays the entire native chart, including its
        // annotations. Enabling radar must not lift those above the raster.
        const bool rasterOverChart = activeRaster_ && !display_.inspecting() && !showsWorldOverview(view, width, height);
        if (shaded || rasterOverChart)
            draws += recordNative(commands, view, basis, width, height, chartTiles.first(nativeFills));
        else
            draws += chartPass(chartTiles);
        if (rasterOverChart) {
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, rasterPipeline_);
            const auto count = recordRaster(commands, *activeRaster_, activeRaster_->bounds, view, basis, width, height);
            if (count) visibilityReport_.visibleLayers |= rasterLayer;
            draws += count;
        }
        if (shaded) {
            draws += recordTerrain(commands, view, basis, width, height);
            if (!activeRaster_) draws += chartPass(chartTiles.subspan(nativeFills));
        }
    }
    draws += recordNightShadow(commands, view, width, height);
    const auto gridDraws = recordGraticule(commands, frame.graticule, width, height);
    visibilityReport_.graticule = gridDraws != 0;
    visibilityReport_.graticuleFrame = gridDraws && graticule_.scene.framed();
    draws += gridDraws;
    std::size_t weatherDraws{};
    if (radar) {
        weatherDraws = recordOverlays(commands, overlays_, frame.overlays, width, height, 1);
        draws += weatherDraws;
        draws += recordRadar(frame, view, width, height);
        draws += chartPass(deferred, upright, true);
    }
    const auto overlayDraws = recordOverlays(commands, overlays_, frame.overlays, width, height, radar ? -1 : 0);
    // The screen layer always finishes the frame, independent of chart z-order.
    const auto uiDraws = recordOverlays(commands, ui_, frame.ui, width, height);
    geometryActivity_.overlayDrawCalls += weatherDraws + overlayDraws + uiDraws;
    draws += overlayDraws + uiDraws;
    if (composition_.draw) composition_.draw(composition_.context,host);
    vkCmdEndRenderPass(commands);
    return draws;
}

std::size_t Renderer::Impl::recordNightShadow(VkCommandBuffer commands, View view, int width, int height) const {
    const Point size{static_cast<double>(width), static_cast<double>(height)};
    const auto strength = sun_ ? nightShadowStrength(view, size) : 0.0;
    if (strength <= 0 || !nightPipeline_) return 0;
    constexpr double perMetre = 2 * std::numbers::pi / worldWidth;
    constexpr double perDegree = std::numbers::pi / 180;
    const auto basis = viewBasis(view);
    const auto right = projectedAtLogicalPixel(view, basis, size, {size.x, size.y / 2});
    const auto bottom = projectedAtLogicalPixel(view, basis, size, {size.x / 2, size.y});
    const auto angles = [&](Point metres) {
        return std::array{static_cast<float>(metres.x * perMetre), static_cast<float>(metres.y * perMetre)};
    };
    auto center = angles(view.center);
    center[0] = static_cast<float>(view.center.x * perMetre - sun_->longitude * perDegree);
    const NightShadow shadow{center, angles({right.x - view.center.x, right.y - view.center.y}),
                             angles({bottom.x - view.center.x, bottom.y - view.center.y}),
                             static_cast<float>(sun_->latitude * perDegree), static_cast<float>(0.45 * strength)};
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, nightPipeline_);
    vkCmdPushConstants(commands, nightLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(shadow), &shadow);
    vkCmdDraw(commands, 3, 1, 0, 0);
    return 1;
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
    const auto& pipeline = protectDepth ? reliefChartFillPipeline_ : reliefFill ? reliefFillPipeline_ : pipeline_;
    VkPipeline boundPipeline{};
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                            0, 1, &(palette ? palette : symbolTexture_.get())->descriptor, 0, nullptr);
    const double scaleX = 2.0 / (width * view.metersPerPixel);
    const double scaleY = -2.0 / (height * view.metersPerPixel);
    const auto oriented = view.rotation != 0.0 || view.tilt != 0.0 ? 1U : 0U;
    // Maintain the same global lattice on both sides of a tile boundary.
    // Reduce the large Mercator coordinates in double precision on the CPU.
    const auto& pattern = (palette ? palette : symbolTexture_.get())->waterPattern;
    Point phase{};
    if (pattern.repeat[0] > 0 && pattern.repeat[1] > 0) {
        const double y = -view.center.y / view.metersPerPixel;
        const auto row = std::floor(y / pattern.repeat[1]);
        phase.x = std::fmod(view.center.x / view.metersPerPixel - row * pattern.rowShift, pattern.repeat[0]);
        phase.y = y - row * pattern.repeat[1];
    }
    const Tile* boundTile{};
    std::size_t drawCount{};
    for (std::size_t index = 0; index < draws.size();) {
        const auto& draw = draws[index++];
        if (!draw.geometry.page) continue;
        const auto firstVertex = draw.firstVertex;
        auto count = draw.vertexCount;
        // Contiguous index ranges with identical transforms can share a draw without changing paint order.
        while (index < draws.size()) {
            const auto& next = draws[index];
            if (next.tile != draw.tile || !next.geometry.page || next.shift != draw.shift ||
                next.tile->origin.x != draw.tile->origin.x || next.tile->origin.y != draw.tile->origin.y ||
                next.layoutOffset != draw.layoutOffset || next.glyphScale != draw.glyphScale ||
                next.firstVertex != firstVertex + count) {
                break;
            }
            count += next.vertexCount;
            ++index;
        }
        const auto& stream = draw.tile->vertices;
        if (boundTile != draw.tile) {
            boundTile = draw.tile;
            const auto selected = (pipeline ? pipeline : pipeline_)[stream.format()];
            if (boundPipeline != selected) {
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, selected);
                boundPipeline = selected;
            }
            const auto buffer = draw.geometry.page->geometry.buffer;
            vkCmdBindVertexBuffers(commands, 0, 1, &buffer, &draw.geometry.byteOffset);
            if (stream.indexCount()) {
                vkCmdBindIndexBuffer(commands, buffer, draw.geometry.byteOffset + stream.vertexBytes().size(),
                                     stream.wide() ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
            }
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
            static_cast<float>(1.0 / view.metersPerPixel), oriented,
            static_cast<std::uint32_t>(chartOffsets(draw.tile->layer, uprightOffsets)),
            reliefFill ? (palette ? 2U : 1U) : 0U,
            {static_cast<float>(draw.layoutOffset.x), static_cast<float>(draw.layoutOffset.y)}, draw.glyphScale,
            stream.uniformColor(), {static_cast<float>(delta.x), static_cast<float>(-delta.y)},
            {static_cast<float>(phase.x), static_cast<float>(phase.y)}};
        if (draw.chartIndex) {
            const auto& chart = *active_[*draw.chartIndex]->chart;
            if (chart.atlas && chart.atlas->basic) transform.light = paletteLight(requestedBasemapPalette_);
            if (const auto& page = chart.meshPage) {
                const auto& r = page->region;
                const auto center = nearestWorldCopy(r.center(), chart.bounds.center().x + draw.shift);
                // A complete page needs no per-vertex Mercator clip
                // transform. Keep clipping partial and wrapped pages against
                // the copy being drawn, including screen-space offsets.
                const auto dx = center.x - view.center.x, dy = center.y - view.center.y;
                if (oriented || std::abs(dx) + (width * 0.5 + 1) * view.metersPerPixel > (r.east - r.west) * 0.5 ||
                    std::abs(dy) + (height * 0.5 + 1) * view.metersPerPixel > (r.north - r.south) * 0.5) {
                    transform.pageCenter = {static_cast<float>(dx), static_cast<float>(dy)};
                    transform.pageScale = {static_cast<float>(2 / (r.east - r.west)),
                                           static_cast<float>(2 / (r.north - r.south))};
                }
            }
        }
        vkCmdPushConstants(commands, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
        if (stream.format() == VertexFormat::glyph) {
            vkCmdDraw(commands, 6, count / 6, 0, firstVertex / 6);
        } else if (stream.indexCount()) {
            vkCmdDrawIndexed(commands, count, 1, firstVertex, 0, 0);
        } else {
            vkCmdDraw(commands, count, 1, firstVertex, 0);
        }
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
              << " raster_prepare_ms=" << p.rasterPrepare / frames
              << " raster_prepare_max_ms=" << p.rasterPrepareMax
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

bool Renderer::Impl::draw(View view, std::span<chart_api::chart::detail::RadarImage> radar) {
    view = presentationView(view, display_);
    const terrain_trace::Scope frameScope("renderer_frame");
    const auto start = Clock::now();
    if (!std::isfinite(view.center.x) || !std::isfinite(view.center.y) ||
        !std::isfinite(view.metersPerPixel) || view.metersPerPixel <= 0 ||
        !std::isfinite(view.rotation) || !std::isfinite(view.tilt)) {
        throw std::invalid_argument("Invalid chart view");
    }
    const auto logical = viewport_ ? Point{viewport_->width,viewport_->height} : windowSize(window_);
    const int width = static_cast<int>(logical.x), height = static_cast<int>(logical.y);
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
    auto& area = chartArea_;
    area = {{0, 0}, extent_};
    if (viewport_) {
        const auto full = windowSize(window_);
        const auto rect = *viewport_;
        if (full.x < rect.x + rect.width || full.y < rect.y + rect.height) return false;
        const auto xScale = extent_.width / full.x, yScale = extent_.height / full.y;
        area.offset = {int32_t(std::round(rect.x * xScale)), int32_t(std::round(rect.y * yScale))};
        area.extent = {uint32_t(std::round((rect.x + rect.width) * xScale) - area.offset.x),
                       uint32_t(std::round((rect.y + rect.height) * yScale) - area.offset.y)};
        if (!area.extent.width || !area.extent.height) return false;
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
    prepareRadar(frame, radar);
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
    const Point drawable{double(area.extent.width), double(area.extent.height)};
    projectUi({static_cast<double>(width), static_cast<double>(height)}, drawable);
    projectOverlays(view, width, height, drawable);
    selectTiles(view, width, height);
    auto chartRasters = selectChartRasters(view, width, height);
    prepareGeometry(frame, chartRasters.inactive);
    prepareOverlays(overlays_, frame.overlays);
    prepareOverlays(ui_, frame.ui);
    if (options_.profile) {
        const auto begin = Clock::now();
        prepareChartRasters(chartRasters);
        const auto elapsed = millis(Clock::now() - begin);
        profile_.rasterPrepare += elapsed;
        profile_.rasterPrepareMax = std::max(profile_.rasterPrepareMax, elapsed);
    } else {
        prepareChartRasters(chartRasters);
    }
    prepareGraticule(frame, view, {static_cast<double>(width), static_cast<double>(height)}, drawable);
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
        prepareOverlays(overlays_, frame.overlays);
        reservationsChanged = !selectedView_;
    }
    if (!reliefMoorings_.empty() && !visibleTerrain_.empty() && !mooringChainPipeline_ &&
        depthFormat_ != VK_FORMAT_UNDEFINED) {
        createDrawPipeline(format_, DrawPass::mooringChain, mooringChainPipeline_);
    }
    prepareMooringChains(view, width, height);
    if (sun_ && !nightPipeline_ &&
        nightShadowStrength(view, {static_cast<double>(width), static_cast<double>(height)}) > 0) {
        createDrawPipeline(format_, DrawPass::night, nightPipeline_);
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
    visibilityReport_.resourceLimitedOverlays = overlays_.limited.size();
    visibilityReport_.rejectedOverlayUpdates = overlays_.scene.rejectedUpdates();
    geometryActivity_.overlayRebuiltMeshes = overlays_.scene.rebuiltMeshes() + ui_.scene.rebuiltMeshes();
    geometryActivity_.overlayRebuiltVertices = overlays_.scene.rebuiltVertices() + ui_.scene.rebuiltVertices();
    visibilityReport_.uiGeneration = ui_.generation;
    // Forecast objects use a reserved id range independent of user overlays.
    visibilityReport_.visibleOverlays = std::ranges::count_if(overlays_.scene.draws(), [](const auto& draw) {
        return !chart_api::chart::forecast::weatherId(draw.id);
    });
    visibilityReport_.uiElements = ui_.scene.draws().size();
    visibilityReport_.resourceLimitedUi = ui_.limited.size();
    visibilityReport_.rejectedUiUpdates = ui_.scene.rejectedUpdates();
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
    uploadOverlayImages(frame.commands, overlays_, frame.overlays);
    uploadOverlayImages(frame.commands, ui_, frame.ui);
    if (graticule_.texture && frame.graticule.count) {
        if (graticule_.texture->uploadSerial == 0) uploadTexture(frame.commands, *graticule_.texture);
        graticule_.texture->lastUse = serial_;
    }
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
    presentedView_.framebuffer = {double(chartArea_.extent.width), double(chartArea_.extent.height)};
    presentedView_.windowScale = windowScale(window_);
    presentedView_.relief = needRelief;
    presentedView_.symbolScale = symbolScale_;
    presentedView_.atlasAlpha = symbolTexture_->pickAlpha;
    presentedView_.rasterAlpha.reset();
    presentedView_.raster.reset();
    if (activeRaster_ && !needRelief && !display_.inspecting() && !showsWorldOverview(view, width, height)) {
        presentedView_.raster = activeRaster_->bounds;
        presentedView_.rasterAlpha = activeRaster_->pickAlpha;
    }
    presentedView_.chartRasters.clear();
    for (const auto& draw : chartRasterDraws_) {
        if (draw.retainedChart) {
            presentedView_.chartRasters.push_back({draw.retainedChart, draw.tile, draw.bounds()});
        } else if (const auto owner = chartOwners_.find(draw.chart); owner != chartOwners_.end()) {
            presentedView_.chartRasters.push_back({owner->second, draw.tile, draw.bounds()});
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
    overlays_.scene.present();
    ui_.scene.present();
    presentedView_.limitedOverlays = overlays_.limited;
    presentedView_.limitedUi = ui_.limited;
    hasPresentedView_ = true;
    basemapViewReady_ = basemapReadyToPresent_;
    if (capture) {
        completeSnapshot(frame, view, width, height);
    }
    return true;
}

} // namespace chart
