// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "relief/loading/detail.hpp"
#include <gdal_utils.h>

namespace chart::relief_loader_detail {

struct GebcoWindow {
    Bounds bounds;
    unsigned stride;

    std::string url(bool types) const {
        return types ? gebcoTypeIdentifierSubsetUrl(bounds, stride) : gebcoSubsetUrl(bounds, stride);
    }
};

GebcoWindow gebcoWindow(Bounds bounds);

// One transfer thread owns at most two temporary source windows. Use the
// original sample lattice and halos for every tile, including the TID grid.
class PackGebco {
    using Grid = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
    struct Product {
        Grid data{nullptr, &GDALClose};
        bool fallback{};
    };
    StagingDirectory scratch_;
    Product heights_, identifiers_;
    GebcoWindow group_{};
    ReliefDownload network_;

    static bool aligned(GDALDataset& grid, const GebcoWindow& window) {
        double t[6];
        const double step = window.stride / 240.0;
        const auto& b = window.bounds;
        return grid.GetRasterCount() == 1 && grid.GetGeoTransform(t) == CE_None &&
               std::abs(t[0] + step/2 - b.west) < 1e-8 && std::abs(t[3] - step/2 - b.north) < 1e-8 &&
               std::abs(t[1]-step) < 1e-10 && std::abs(t[5]+step) < 1e-10 && t[2] == 0 && t[4] == 0 &&
               std::abs(b.west + (grid.GetRasterXSize()-1)*step - b.east) < 1e-8 &&
               std::abs(b.north - (grid.GetRasterYSize()-1)*step - b.south) < 1e-8;
    }

    static Grid open(const fs::path& file) {
        registerGdalDrivers();
        const char* drivers[]{"netCDF", nullptr};
        return Grid(static_cast<GDALDataset*>(GDALOpenEx(platform::narrow(file).c_str(),
                    GDAL_OF_RASTER | GDAL_OF_READONLY, drivers, nullptr, nullptr)), &GDALClose);
    }

    bool crop(Product& product, const GebcoWindow& tile, const fs::path& target) {
        const auto count = [&](double delta) { return std::lround(delta * 240 / group_.stride); };
        const auto x = std::to_string(count(tile.bounds.west - group_.bounds.west));
        const auto y = std::to_string(count(group_.bounds.north - tile.bounds.north));
        const auto w = std::to_string(1 + count(tile.bounds.east - tile.bounds.west));
        const auto h = std::to_string(1 + count(tile.bounds.north - tile.bounds.south));
        const char* args[]{"-of","netCDF","-co","FORMAT=NC","-co","WRITE_GDAL_TAGS=NO",
                           "-srcwin",x.c_str(),y.c_str(),w.c_str(),h.c_str(),nullptr};
        std::unique_ptr<GDALTranslateOptions, decltype(&GDALTranslateOptionsFree)> opts(
            GDALTranslateOptionsNew(const_cast<char**>(args), nullptr), &GDALTranslateOptionsFree);
        if (!opts) return false;
        auto output = GDALTranslate(platform::narrow(target).c_str(), product.data.get(), opts.get(), nullptr);
        if (!output) return false;
        GDALClose(output);
        const auto reopened = open(target);
        return reopened && aligned(*reopened, tile);
    }

    void transfer(const GebcoWindow& tile, std::string_view url, const fs::path& target, std::stop_token stop) {
        const bool types = url == tile.url(true);
        if (!types && url != tile.url(false)) throw std::logic_error("Unexpected GEBCO request");
        auto& product = types ? identifiers_ : heights_;
        if (!product.fallback && !product.data) {
            const auto path = scratch_.path / (types ? "tid.nc" : "elevation.nc");
            fs::remove(path);
            network_(group_.url(types), path, stop);
            if (stop.stop_requested()) return;
            if (readableRawGrid(path, Source::gebco, true, fs::file_size(path), false, stop))
                product.data = open(path);
            if (stop.stop_requested()) return;
            product.fallback = !product.data || !aligned(*product.data, group_);
        }
        if (!product.fallback && crop(product, tile, target)) return;
        // A different GDAL driver or service lattice must never silently
        // resample a source. Fall back to the ordinary individual download.
        product.fallback = true;
        fs::remove(target);
        network_(url, target, stop);
    }

public:
    PackGebco(const fs::path& cache, ReliefDownload network)
        : scratch_(cache), network_(std::move(network)) {}

    static int blockSide(int zoom) { return zoom == 10 ? 16 : 8; }

    static auto key(ReliefTile t) {
        const int side = blockSide(t.zoom);
        return std::tuple(t.zoom,t.x/side,t.y/side);
    }

    ReliefDownload select(ReliefTile tile) {
        if (tile.zoom < 5 || tile.zoom > 10) return {};
        const auto window = gebcoWindow(geographicRequest(requestBounds(tile)));
        const auto& b = window.bounds;
        // Clamped edge queries may start between two grid centres.
        if (b.west <= -180 || b.east >= 180 || b.south <= -90 || b.north >= 90) return {};
        if (group_.stride != window.stride || !group_.bounds.contains(b)) {
            heights_ = {};
            identifiers_ = {};
            const auto [z,x,y] = key(tile);
            const int side = blockSide(z);
            group_ = {};
            auto region = window;
            // Keep each request in one world copy. The two edge columns
            // still use their original single-tile URLs.
            for (int i : {0, side-1}) for (int j : {0, side-1}) {
                const int column = std::clamp(x*side+i, 1, (1<<z)-2);
                const auto edge = gebcoWindow(geographicRequest(requestBounds({z,column,y*side+j})));
                if (edge.stride != window.stride) return {};
                region.bounds.merge(edge.bounds);
            }
            group_ = region;
        }
        return [this,window](auto url, const auto& path, auto stop) { transfer(window, url, path, stop); };
    }
};
} // namespace chart::relief_loader_detail
