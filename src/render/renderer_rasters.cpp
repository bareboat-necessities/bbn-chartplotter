/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

namespace chart {
namespace {

std::optional<Bounds> rasterOverlap(Bounds first, Bounds second) {
    const auto shift = nearestWorldCopy(second.center(), first.center().x).x - second.center().x;
    const Bounds intersection{std::max(first.west, second.west + shift), std::max(first.south, second.south),
                              std::min(first.east, second.east + shift), std::min(first.north, second.north)};
    if (intersection.west < intersection.east && intersection.south < intersection.north) return intersection;
    return {};
}

// Keep the current page intact when a drag exposes new edges. Clip a
// previously uploaded tile in its own world copy. Painting it underneath
// the whole page would change partially transparent cutlines and picks.
template<class Emit>
void uncoveredRaster(Bounds tile, Bounds current, Emit emit) {
    // rasterOverlap moves the page into the canonical tile's world copy.
    const auto cut = rasterOverlap(tile, current);
    if (!cut) {
        emit(tile);
        return;
    }
    if (tile.west < cut->west) emit(Bounds{tile.west, tile.south, cut->west, tile.north});
    if (tile.east > cut->east) emit(Bounds{cut->east, tile.south, tile.east, tile.north});
    if (tile.south < cut->south) emit(Bounds{cut->west, tile.south, cut->east, cut->south});
    if (tile.north > cut->north) emit(Bounds{cut->west, cut->north, cut->east, tile.north});
}

// A lower tile may span multiple ready upper tiles. Subtract only fully
// opaque interiors, with a small fixed fragmentation limit. In a complex
// quilt, fall back to painting the underlay.
bool coveredByQuilt(Bounds tile, std::span<const ChartRasterDraw> upper) {
    if (upper.empty() || upper.size() > 256) return false;
    std::array<Bounds, 32> gaps;
    gaps[0] = tile;
    std::size_t count = 1;
    for (const auto& draw : upper) {
        if (!draw.texture->rasterOpaque) continue;
        const auto overlap = rasterOverlap(tile, draw.bounds());
        if (!overlap) continue;
        for (auto i = count; i-- > 0;) {
            const auto gap = gaps[i];
            const auto& cut = *overlap;
            if (cut.east <= gap.west || cut.west >= gap.east ||
                cut.north <= gap.south || cut.south >= gap.north) continue;
            if (count + 3 > gaps.size()) return false;
            gaps[i] = gaps[--count];
            if (gap.west < cut.west) gaps[count++] = {gap.west, gap.south, cut.west, gap.north};
            if (gap.east > cut.east) gaps[count++] = {cut.east, gap.south, gap.east, gap.north};
            const auto west = std::max(cut.west, gap.west);
            const auto east = std::min(cut.east, gap.east);
            if (gap.south < cut.south) gaps[count++] = {west, gap.south, east, cut.south};
            if (gap.north > cut.north) gaps[count++] = {west, cut.north, east, gap.north};
        }
        if (!count) return true;
    }
    return false;
}

// This runs while recording a frame. Combine whole pixels, one row at a time.
bool opaque(const Raster& raster) {
    const auto pitch = std::size_t{raster.width} * 4;
    for (std::size_t row = 0; row + pitch <= raster.rgba.size() && pitch; row += pitch) {
        std::uint32_t all = 0xffffffff;
        for (std::size_t i = 0; i < pitch; i += 4) {
            std::uint32_t pixel;
            std::memcpy(&pixel, raster.rgba.data() + row + i, sizeof(pixel));
            all &= pixel;
        }
        if (std::bit_cast<std::array<std::uint8_t, 4>>(all)[3] != 255) return false;
    }
    return true;
}

} // namespace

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

void Renderer::Impl::rememberRasterPage(const Chart& chart) {
    if (!chart.rasterPage || !chart.meshPage || !chart.generation) return;
    const auto& page = *chart.rasterPage;
    if (page.tiles.empty() || page.requestedMetresPerPixel <= 0) return;
    const bool filtered = !originalRaster_ && !page.filteredTiles.empty();
    const auto& tiles = filtered ? page.filteredTiles : page.tiles;
    // Keep only small descriptors for recent single-step reversals. Require
    // the exact edition and a complete set of uploads again when drawing.
    // A zoom step can now have both an original and a refined page.
    constexpr std::size_t maxRecentPages = 16;
    if (recentRasterPages_.size() == maxRecentPages) recentRasterPages_.erase(recentRasterPages_.begin());
    recentRasterPages_.push_back({chart.generation->version(), chart.id(), *chart.meshPage,
        // A half- or quarter-size preview carries the final request scale.
        // Treat it as an overview when deciding what can replace a sharp page.
        std::max(page.requestedMetresPerPixel, page.metresPerPixel), {tiles.begin(), tiles.end()}, filtered});
}

ChartRasterSelection Renderer::Impl::selectChartRasters(View view, int width, int height) {
    chartRasterDraws_.clear();
    ChartRasterSelection selection;
    std::unordered_set<RasterTextureKey> visible;
    const bool showRasters = !display_.inspecting() && (shadesChart(view) || !showsRelief(view, width, height)) &&
        !showsWorldOverview(view, width, height);
    if (showRasters) {
        const ViewFootprint footprint(view, {static_cast<double>(width), static_cast<double>(height)});
        const auto inView = [&](Bounds bounds) {
            return std::ranges::any_of(footprint.shifts(bounds), [&](double shift) {
                return footprint.intersects(bounds, shift);
            });
        };
        for (const auto* entry : active_) {
            if (!entry->chart->rasterPage) continue;
            const auto& page = *entry->chart->rasterPage;
            ChartRasterSelection::Sheet sheet;
            const auto add = [&](ChartRasterDraw draw, std::vector<ChartRasterDraw>& target) {
                const auto bounds = draw.bounds();
                if (!bounds.valid() || bounds.west == bounds.east || bounds.south == bounds.north ||
                    !draw.raster().bounds.contains(bounds) || !inView(bounds)) return;
                target.push_back(std::move(draw));
            };
            if (page.tiles.empty()) {
                if (!page.raster.rgba.empty()) add({entry->chart, {}}, sheet.requested);
            } else {
                for (const auto& tile : page.tiles) {
                    if (tile && !tile->raster.rgba.empty()) add({entry->chart, tile}, sheet.requested);
                }
                if (!originalRaster_) {
                    for (const auto& tile : page.filteredTiles) {
                        if (tile && !tile->raster.rgba.empty()) add({entry->chart, tile}, sheet.filtered);
                    }
                }
            }
            // The loader is asynchronous. On a reversal the correct scale
            // may already be in Vulkan while the active page still describes
            // the last camera. Use a whole compatible page for this frame.
            const auto& chart = *entry->chart;
            const bool currentScale = sameRasterScale(std::max(page.requestedMetresPerPixel, page.metresPerPixel),
                view.metersPerPixel, page.minimumProjectedMetresPerPixel);
            const bool complete = chartMeshCovers(chart.bounds, chart.meshPage, footprint.bounds());
            if (chart.generation && chart.meshPage && (!currentScale || !complete)) {
                std::vector<ChartRasterDraw> edges;
                for (const auto& prior : recentRasterPages_ | std::views::reverse) {
                    if (prior.id != chart.id() || prior.version != chart.generation->version() ||
                        (prior.filtered && originalRaster_)) continue;
                    const bool match = sameRasterScale(prior.requestedScale, view.metersPerPixel,
                                                       page.minimumProjectedMetresPerPixel);
                    const bool replace = match && (!currentScale || prior.filtered || sheet.filtered.empty()) &&
                        chartMeshCovers(chart.bounds, prior.page, footprint.bounds());
                    if (!replace && (complete || !edges.empty())) continue;
                    std::vector<ChartRasterDraw> ready;
                    for (const auto& weak : prior.tiles) {
                        auto tile = weak.lock();
                        if (!tile) {
                            if (replace) { ready.clear(); break; }
                            continue;
                        }
                        if (!inView(tile->bounds)) continue;
                        const auto texture = chartRasterTextures_.find(tile.get());
                        if (texture == chartRasterTextures_.end() || texture->second->rasterSourceExpired() ||
                            !texture->second->uploadSerial) {
                            if (replace) { ready.clear(); break; }
                            continue;
                        }
                        if (replace) {
                            ready.push_back({&chart, std::move(tile)});
                        } else {
                            uncoveredRaster(tile->bounds, chart.meshPage->region, [&](Bounds bounds) {
                                if (inView(bounds)) edges.push_back({&chart, tile, nullptr, {}, bounds});
                            });
                        }
                    }
                    if (ready.empty()) continue;
                    sheet.requested = std::move(ready);
                    sheet.filtered.clear();
                    edges.clear();
                    break;
                }
                // Both alternatives use the same already uploaded margins.
                sheet.requested.insert(sheet.requested.end(), edges.begin(), edges.end());
                if (!sheet.filtered.empty()) sheet.filtered.insert(sheet.filtered.end(), edges.begin(), edges.end());
            }
            if (sheet.requested.empty()) continue;
            for (const auto& draw : sheet.requested) visible.insert(draw.key());
            for (const auto& draw : sheet.filtered) visible.insert(draw.key());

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
                    ChartRasterDraw draw{prior.chart.get(), prior.tile, nullptr, prior.chart, prior.bounds};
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
    // Reclaim temporary previews before the finished pages that a wheel
    // reversal can reuse. In original mode the preference reverses too.
    std::ranges::sort(selection.inactive, std::greater{}, [&](const RasterTextureKey& key) {
        const auto& texture = *chartRasterTextures_.at(key);
        return std::pair{texture.rasterFiltered != originalRaster_, texture.lastUse};
    });
    auto budget = showRasters ? inactiveRasterTileBytes : 0;
    if (budget && options_.resources) {
        const auto status = options_.resources->snapshot();
        // Geometry and higher-priority uploads reclaim inactive textures
        // one at a time. A pressure signal alone need not discard them all.
        budget = std::min<VkDeviceSize>(budget, status.budget.gpuBytes / 8);
    }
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
    const auto prepare = [&](const ChartRasterDraw& draw, bool optional) -> Texture* {
        const auto key = draw.key();
        const auto existing = chartRasterTextures_.find(key);
        if (existing != chartRasterTextures_.end()) return existing->second.get();
        const auto& raster = draw.raster();
        for (;;) {
            try {
                auto texture = createTexture({raster.width, raster.height}, raster.rgba, nullptr, Priority::visibleChart);
                texture->bounds = raster.bounds;
                if (draw.tile) {
                    texture->rasterSource.emplace(draw.tile);
                    texture->rasterFiltered = draw.tile->filtered;
                    // Count guards too. Even a transparent neighbour can
                    // affect sampling along an otherwise opaque edge.
                    texture->rasterOpaque = opaque(raster);
                } else if (const auto owner = chartOwners_.find(draw.chart); owner != chartOwners_.end()) {
                    texture->rasterSource.emplace(owner->second);
                }
                return chartRasterTextures_.emplace(key, std::move(texture)).first->second.get();
            } catch (const GpuBudgetExceeded&) {
                if (optional) return nullptr;
                if (reclaimTerrain(TerrainReclaim::detail)) continue;
                if (reclaimRasterTextureBudget(selection.inactive)) continue;
                if (reclaimBasemapGeometry()) continue;
                if (reclaimTerrain(TerrainReclaim::fallback)) continue;
                if (reclaimGraticule()) continue;
                if (!blockedChartRasterTerrain_) blockedChartRasterTerrain_ = pendingTerrainFence();
                ++visibilityReport_.resourceLimitedRasterPages;
                return nullptr;
            }
        }
    };
    // Never publish half a filtered sheet. Keep original coverage and
    // avoid evicting terrain or vector data for an optional replacement.
    const auto refine = [&](ChartRasterSelection::Sheet& sheet) {
        if (sheet.filtered.size() != sheet.requested.size()) return false;
        std::size_t needed{};
        for (const auto& draw : sheet.filtered) {
            if (!chartRasterTextures_.contains(draw.key())) needed += 2 * draw.raster().rgba.size();
        }
        // An image and its staging buffer each require at least the pixel
        // bytes. Actual Vulkan allocations may need additional alignment.
        while (needed && options_.resources && gpuUploadHeadroom() < needed) {
            if (!reclaimRasterTextureBudget(selection.inactive)) return false;
        }
        std::vector<RasterTextureKey> allocated;
        for (auto& draw : sheet.filtered) {
            if (!chartRasterTextures_.contains(draw.key())) allocated.push_back(draw.key());
            draw.texture = prepare(draw, true);
            if (!draw.texture) {
                // None of these new textures have been submitted.
                for (auto key : allocated) chartRasterTextures_.erase(key);
                return false;
            }
        }
        return true;
    };
    for (auto& sheet : selection.sheets | std::views::reverse) {
        // Higher-priority sheets have already secured their textures.
        // Cull the matching original and filtered interiors together.
        if (!chartRasterDraws_.empty()) {
            const auto hidden = [&](const ChartRasterDraw& draw) {
                return draw.tile && coveredByQuilt(draw.bounds(), chartRasterDraws_);
            };
            std::erase_if(sheet.requested, hidden);
            std::erase_if(sheet.filtered, hidden);
            if (sheet.requested.empty()) continue;
        }
        if (refine(sheet)) {
            for (auto& draw : sheet.filtered | std::views::reverse) chartRasterDraws_.push_back(std::move(draw));
            continue;
        }
        std::vector<Bounds> missing;
        for (auto& draw : sheet.requested | std::views::reverse) {
            draw.texture = prepare(draw, false);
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

bool Renderer::Impl::chartRasterUploadMayRetry() {
    if (!blockedChartRasterHeadroom_) return false;
    if (pollCompletedFrames()) releaseCompletedTextures();
    return gpuUploadHeadroom() > *blockedChartRasterHeadroom_ ||
           (blockedChartRasterTerrain_ && *blockedChartRasterTerrain_ <= completedSerial_);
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
                                         ViewBasis basis, int width, int height, bool filtered) const {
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
        if (draws == 0) {
            vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, rasterLayout_,
                                    0, 1, &texture.descriptor, 0, nullptr);
        }
        const auto corner = [&](double x, double y) {
            const Point delta{x + (shift - view.center.x), y - view.center.y};
            return std::array{static_cast<float>(dot(delta, basis.horizontal) * scaleX),
                              static_cast<float>(dot(delta, basis.vertical) * scaleY)};
        };
        const auto start = rasterCoordinates(texture.bounds, {bounds.west, bounds.north});
        const auto end = rasterCoordinates(texture.bounds, {bounds.east, bounds.south});
        const RasterTransform transform{{corner(bounds.west, bounds.north), corner(bounds.east, bounds.north),
                                         corner(bounds.west, bounds.south), corner(bounds.east, bounds.south)},
                                        {static_cast<float>(start.x), static_cast<float>(start.y)},
                                        {static_cast<float>(end.x), static_cast<float>(end.y)}, filtered,
                                        paletteLight(requestedBasemapPalette_)};
        vkCmdPushConstants(commands, rasterLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
        vkCmdDraw(commands, 4, 1, 0, 0);
        ++draws;
    }
    return draws;
}

} // namespace chart
