/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"

namespace chart {

void Renderer::Impl::selectTiles(View view, int width, int height) {
    if (selectedView_ && selectedWidth_ == width && selectedHeight_ == height && *selectedView_ == view) return;
    selectedView_ = view;
    presentedGeometryDirty_ = true;
    selectedWidth_ = width;
    selectedHeight_ = height;
    visible_.clear();
    reliefMoorings_.clear();
    visibilityReport_ = {};
    visibilityFindings_.clear();
    const ViewFootprint footprint(view, {static_cast<double>(width), static_cast<double>(height)}, symbolMargin(symbolScale_));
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
    visibilityReport_.visibleLayers = 0;
    visibilityReport_.lightFigures = visibilityReport_.chartText = false;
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
                if (draw.chartIndex && reclaimGraticule()) continue;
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
        if (draw.geometry.page) {
            visibilityReport_.visibleLayers |= layerBit(draw.tile->layer);
            visibilityReport_.lightFigures |= draw.lightFigure;
            visibilityReport_.chartText |= draw.chartText;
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
                reusableBytes = std::min<VkDeviceSize>(reusableBytes, draw.tile->vertices.uploadBytes());
                complete = false;
                break;
            }
        }
        if (complete) {
            basemapDraws_.insert(basemapDraws_.end(), draws.begin(), draws.end());
            presentedBasemapPages_.push_back(batch.geometry);
            for (const auto& draw : draws) visibilityReport_.visibleLayers |= layerBit(draw.tile->layer);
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

ResidentTile Renderer::Impl::uploadTile(const Tile& tile, Frame& frame, bool basemap) {
    if (tile.vertices.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("Cached chart tile exceeds Vulkan's draw count limit");
    }
    const VkDeviceSize size = tile.vertices.uploadBytes();
    const auto available = std::ranges::find_if(pages_ | std::views::reverse,
        [basemap](const auto& page) { return page->basemap == basemap; });
    Page* page = available == pages_.rend() ? nullptr : available->get();
    if (!page || page->geometry.capacity - page->used < size) {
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
        tile.vertices.upload(page->geometry.mapped + page->used);
    } else {
        const auto required = uploadBytes_ + size;
        if (frame.staging.capacity < required) {
            const VkDeviceSize capacity = ((required - 1) / pageBytes + 1) * pageBytes;
            createBuffer(frame.staging, capacity, BufferPurpose::upload, priority);
        }
        uploads_.push_back({page, &tile.vertices, {uploadBytes_, page->used, size}});
        uploadBytes_ += size;
    }
    const ResidentTile geometry{page, page->used,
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
        upload.vertices->upload(frame.staging.mapped + upload.copy.srcOffset);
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
    barrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
    vkCmdPipelineBarrier(frame.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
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

bool Renderer::Impl::basemapUploadMayRetry() {
    if (!blockedBasemapUpload_) return false;
    if (pollCompletedFrames("Vulkan basemap retirement frame status")) {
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

} // namespace chart
