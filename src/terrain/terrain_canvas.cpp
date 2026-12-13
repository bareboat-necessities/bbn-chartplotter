/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_canvas.hpp"

#include "terrain/terrain_source.hpp"

#include <condition_variable>
#include <mutex>

namespace chart {

class TerrainCanvas::Impl {
public:
    Impl(WorkerPool& preparation, TerrainCanvasOptions options)
        : preparation_(preparation), options_(std::move(options)) {
        if (options_.providers[static_cast<std::size_t>(ReliefProvider::gebco)]) {
            auto source = std::make_shared<WorldTerrainSource>(
                options_.cacheDirectory, std::filesystem::path{}, options_.resources);
            engine_ = std::make_unique<TerrainEngine>(preparation_, TerrainEngineOptions{
                .load = [source](TerrainTileId id, std::stop_token stop) { return source->load(id, stop); },
                .wake = options_.wake,
                .resources = options_.resources,
                .maxPending = 1,
            });
        }
    }

    void addChart(const Chart& chart) { enc_.add(chart); }

    TerrainCanvasFrame update(View view, Point size, Activity charts, bool active, bool approaching, bool regional) {
        TerrainCanvasFrame frame;
        if (engine_) frame.surface = engine_->frame(view, size, active || approaching, !options_.viewportOnly);

        const bool detailEnabled = regional && (active || approaching);
        if (detailEnabled && !regional_) {
            regional_ = std::make_unique<ReliefLoader>(preparation_, options_.cacheDirectory, options_.offline,
                options_.viewportOnly, options_.prefetchNm, options_.wake, options_.datums,
                ReliefRasterSource{.providers = options_.providers}, options_.resources);
        }
        if (!regional_) {
            frame.regionalReady = true;
            return frame;
        }

        if (regional_->requestViewport(view, size, charts, detailEnabled, enc_)) regionalReady_ = false;
        if (auto update = regional_->take(); update && detailEnabled) {
            frame.regionalReadyChanged = update->ready && !regionalReady_;
            regionalReady_ = update->ready;
            limited_ = update->resourceLimited;
            datum_ = std::move(update->datum);
            std::vector<std::shared_ptr<const ReliefMesh>> meshes;
            meshes.reserve(update->meshes.size());
            for (auto& [id, mesh] : update->meshes) meshes.push_back(std::move(mesh));
            if (meshes != meshes_) {
                meshes_ = std::move(meshes);
                dirtyRegional_ = true;
            }
            std::vector<Bounds> protectedAreas;
            protectedAreas.reserve(update->unmeshedDatumTiles.size());
            for (const auto tile : update->unmeshedDatumTiles) protectedAreas.push_back(reliefTileBounds(tile));
            if (protectedAreas != protected_) {
                protected_ = std::move(protectedAreas);
                dirtyRegional_ = true;
            }
        }
        const bool drawDetail = active && regional;
        if (dirtyRegional_ && drawDetail) {
            frame.constrained = meshes_;
            frame.protectedNauticalAreas = protected_;
            dirtyRegional_ = false;
        }
        frame.resourceLimited = frame.surface.resourceLimited + (detailEnabled ? limited_ : 0);
        frame.regionalAvailable = drawDetail && !meshes_.empty();
        frame.regionalReady = !drawDetail || regionalReady_;
        if (drawDetail) frame.datum = datum_;
        return frame;
    }

    void cancel() {
        if (regional_) regional_->cancel();
        engine_.reset();
    }

private:
    WorkerPool& preparation_;
    TerrainCanvasOptions options_;
    std::unique_ptr<TerrainEngine> engine_;
    EncReliefSources enc_;
    std::unique_ptr<ReliefLoader> regional_;
    ReliefDatumSummary datum_;
    std::vector<std::shared_ptr<const ReliefMesh>> meshes_;
    std::vector<Bounds> protected_;
    std::size_t limited_{};
    bool regionalReady_{};
    bool dirtyRegional_{};
};

TerrainCanvas::TerrainCanvas(WorkerPool& preparation, TerrainCanvasOptions options)
    : impl_(std::make_unique<Impl>(preparation, std::move(options))) {}
TerrainCanvas::~TerrainCanvas() = default;
void TerrainCanvas::addChart(const Chart& chart) { impl_->addChart(chart); }
TerrainCanvasFrame TerrainCanvas::update(View view, Point logicalSize, Activity charts,
                                         bool active, bool approaching, bool regional) {
    return impl_->update(view, logicalSize, charts, active, approaching, regional);
}
void TerrainCanvas::cancel() { impl_->cancel(); }

std::size_t prepareWorldTerrain(WorkerPool& workers, const std::filesystem::path& cache,
                                const std::shared_ptr<ResourceManager>& resources, View view, Point logicalSize) {
    auto source = std::make_shared<WorldTerrainSource>(cache, std::filesystem::path{}, resources);
    std::mutex mutex;
    std::condition_variable completion;
    bool woke{};
    TerrainEngine engine(workers, {
        .load = [source](TerrainTileId id, std::stop_token stop) { return source->load(id, stop); },
        .wake = [&] {
            {
                const std::lock_guard lock(mutex);
                woke = true;
            }
            completion.notify_one();
        },
        .resources = resources,
        .maxPending = 1,
    });
    for (;;) {
        auto frame = engine.frame(view, logicalSize, true);
        if (!frame.pending) return frame.tiles.size();
        std::unique_lock lock(mutex);
        completion.wait_for(lock, std::chrono::milliseconds(250), [&] { return woke; });
        woke = false;
    }
}

} // namespace chart
