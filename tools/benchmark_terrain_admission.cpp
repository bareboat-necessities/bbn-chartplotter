/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "render/renderer.hpp"
#include "terrain/terrain_source.hpp"

#include <SDL.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using namespace chart;

constexpr int width = 640;
constexpr int height = 400;
constexpr int finestLevel = 8;

struct Video {
    Video() {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) throw std::runtime_error(SDL_GetError());
    }
    ~Video() { SDL_Quit(); }
};

TerrainTileId tileAt(Point point, int zoom) {
    const int count = 1 << zoom;
    return {zoom, static_cast<int>(std::floor((point.x / worldWidth + 0.5) * count)),
        static_cast<int>(std::floor((0.5 - point.y / worldWidth) * count))};
}

void writeFrame(Renderer& renderer, const std::filesystem::path& directory, unsigned frame) {
    const auto image = renderer.takeSnapshot();
    if (!image || image->width != width || image->height != height) throw std::runtime_error("Invalid Vulkan capture");
    std::ofstream file(directory / (std::to_string(frame) + ".rgba"), std::ios::binary);
    file.write(reinterpret_cast<const char*>(image->rgba.data()), image->rgba.size());
    if (!file) throw std::runtime_error("Cannot write Vulkan capture");
}

void replay(SDL_Window* window, View view, const std::vector<std::shared_ptr<const HeightTile>>& tiles,
            int run, const std::filesystem::path& captureDirectory) {
    Renderer renderer(window, {.samples = 1});
    if (!renderer.prepareDrawable()) throw std::runtime_error("Drawable unavailable");
    renderer.setTerrainTiles({tiles.front()}, false);
    for (int frame = 0; frame < 2; ++frame) {
        SDL_PumpEvents();
        if (!renderer.draw(view) || !renderer.presentedTerrainTile({}, tiles.front().get())) {
            throw std::runtime_error("Failed to present coarse terrain");
        }
    }

    const auto start = Clock::now();
    const auto& detail = tiles.back();
    renderer.setTerrainTiles(tiles, false);
    std::optional<double> any, contribution, admission, settled;
    unsigned frames = 0;
    while (!settled && Clock::now() < start + std::chrono::seconds(5)) {
        SDL_PumpEvents();
        if (!captureDirectory.empty()) renderer.requestSnapshot();
        if (renderer.draw(view)) {
            ++frames;
            if (!captureDirectory.empty()) writeFrame(renderer, captureDirectory, frames);
            const double elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            if (!any) {
                for (const auto& tile : tiles) {
                    if (tile->id.zoom && renderer.presentedTerrainTile(tile->id, tile.get(), true)) {
                        any = elapsed;
                        break;
                    }
                }
            }
            if (!contribution && renderer.presentedTerrainTile(detail->id, detail.get(), true)) contribution = elapsed;
            if (!admission && renderer.presentedTerrainTile(detail->id, detail.get())) admission = elapsed;
            if (admission && !renderer.visibilityReport().terrainTransitionPending) settled = elapsed;
        }
        SDL_Delay(2);
    }
    if (!any || !contribution || !admission || !settled) throw std::runtime_error("Refined cut did not settle");
    if (run > 0) {
        std::cout << run << ',' << *any << ',' << *contribution << ',' << *admission << ',' << *settled << ',' << frames << '\n';
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3 || argc > 4) {
            throw std::runtime_error("Usage: terrain-admission-benchmark CACHE {hawaii|new-york} [CAPTURE_DIR]");
        }
        const std::string_view camera = argv[2];
        if (camera != "hawaii" && camera != "new-york") throw std::runtime_error("Unknown camera");
        const auto coordinate = toProjected(camera == "hawaii" ? GeoPoint{-155.60, 19.48} : GeoPoint{-73.99, 40.71});
        const auto target = tileAt(coordinate, finestLevel);
        const auto probe = terrainTileBounds(target).center();

        WorldTerrainSource source(argv[1]);
        if (!source.refresh()) throw std::runtime_error("Terrain data unavailable");
        std::vector<std::shared_ptr<const HeightTile>> tiles;
        for (int zoom = 0; zoom <= finestLevel; ++zoom) {
            auto tile = source.load(tileAt(probe, zoom));
            if (!tile || !validTerrainTileId(tile->id)) throw std::runtime_error("Missing hierarchy tile");
            tiles.push_back(std::move(tile));
        }
        const auto nativeMetres = tiles.back()->provenance.resolutionMetres;
        if (nativeMetres <= 0 || nativeMetres > 600 || tiles.back()->provenance.source != "GEBCO") {
            throw std::runtime_error("The target tile requires the full native GEBCO grid");
        }

        const Video video;
        const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
            SDL_CreateWindow("Late admission benchmark", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                             width, height, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
        if (!window) throw std::runtime_error(SDL_GetError());
        View view{probe, 70, 25, 65};
        view.relief.mode = ReliefPresentation::exploration;
        if (argc == 4) {
            const std::filesystem::path output = argv[3];
            std::filesystem::create_directories(output);
            if (!std::filesystem::is_empty(output)) throw std::runtime_error("Capture directory must be empty");
            replay(window.get(), view, tiles, 0, output);
        } else {
            std::cout << "run,first_contribution_ms,target_contribution_ms,target_admission_ms,settled_ms,frames\n";
            for (int run = 0; run <= 5; ++run) replay(window.get(), view, tiles, run, {});
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
