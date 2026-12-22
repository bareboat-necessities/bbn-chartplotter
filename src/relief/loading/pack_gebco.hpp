// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "relief/loading/detail.hpp"
#include <gdal_utils.h>
#include <iomanip>
#include <utility>
#include <openssl/evp.h>
#include "relief/world_relief.hpp"
#include "cache/cache_lock.hpp"
#include <cpl_string.h>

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

    Grid world_{nullptr, &GDALClose}, codes_{nullptr, &GDALClose};

    fs::path native_;
    bool bulkTypes_{};

    static bool verified(const fs::path& path, std::uintmax_t bytes, std::string_view expected,
                         std::stop_token stop) {
        std::error_code ec;
        if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) != bytes) return false;
        std::ifstream file(path, std::ios::binary);
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) return false;
        std::vector<char> buffer(1 << 20);
        while (bytes) {
            if (stop.stop_requested()) return false;
            const auto n = std::min<std::uintmax_t>(bytes, buffer.size());
            if (!file.read(buffer.data(), n) || EVP_DigestUpdate(ctx.get(), buffer.data(), n) != 1) return false;
            bytes -= n;
        }
        std::array<unsigned char,32> digest{};
        if (EVP_DigestFinal_ex(ctx.get(), digest.data(), nullptr) != 1) return false;
        std::ostringstream out;
        out.imbue(std::locale::classic());
        for (auto b : digest) out << std::hex << std::setfill('0') << std::setw(2) << unsigned(b);
        return out.str() == expected;
    }

    // Delay both full-file reads until a pack actually misses the raw cache.
    // A custom world grid must never acquire GEBCO provenance.
    void prepare(bool types, std::stop_token stop) {
        if (!native_.empty()) {
            auto path = std::exchange(native_, fs::path{});
            // Imports and world refreshes publish by rename under this lock.
            // Keep the verified file in place until GDAL owns its open handle.
            const CacheLock lock(path.string() + ".lock", stop, LOCK_SH);
            if (verified(path, 7466018396ULL, "71ceeb56a4b917a3f2d9fe3c6da8e7c5c5e6d8185b373eca6bac9a4d61cb3223", stop))
                world_ = open(path);
            if (world_) std::clog << "Using local GEBCO 2026 elevations for pack crops\n";
        }
        if (!types || !world_ || !std::exchange(bulkTypes_, false) || stop.stop_requested()) return;
        constexpr auto bytes = 3733523740ULL;
        const auto file = scratch_.path / "global-tid.nc";
        try {
            if (fs::space(scratch_.path).available < bytes + (4ULL << 30)) return;
            downloadChartPackage("https://dap.ceda.ac.uk/thredds/fileServer/bodc/gebco/global/gebco_2026/"
                                 "type_identifier_grid/netcdf/gebco_2026_tid.nc", file, bytes,
                [stop](const fs::path& path) {
                    if (!verified(path, bytes, "1a7f083ca2e7520720247aa3c5afa37a6407cb011bacb8c4cfebc4abdd9af9a4", stop))
                        throw std::runtime_error("Invalid GEBCO 2026 identifier grid");
                }, stop, {}, 900);
            if (!stop.stop_requested()) codes_ = open(file);
            if (codes_) std::clog << "Using bulk GEBCO 2026 identifiers for pack crops\n";
        } catch (const std::exception& e) {
            discardChartDownload(file);
            if (!stop.stop_requested()) std::clog << "Using GEBCO identifier subsets after " << e.what() << '\n';
        }
    }

public:
    static bool extract(GDALDataset& grid, const GebcoWindow& tile, const fs::path& target) {
        const auto& b = tile.bounds;
        const int stride = static_cast<int>(tile.stride);
        const int width = 1 + std::lround((b.east - b.west)*240/stride);
        const int height = 1 + std::lround((b.north - b.south)*240/stride);
        // GDAL nearest reads floor((i + 0.5) * stride). Offset the
        // source rectangle so every lookup lands on the NCSS sample.
        const int x = std::lround((b.west+180)*240 - 0.5) - stride/2;
        const int y = std::lround((90-b.north)*240 - 0.5) - stride/2;
        if (x < 0 || y < 0 || x+width*stride > grid.GetRasterXSize() ||
            y+height*stride > grid.GetRasterYSize()) return false;
        const double half = stride / 480.0;
        std::ostringstream command;
        command.imbue(std::locale::classic());
        command << std::setprecision(17)
                << "-of netCDF -co FORMAT=NC -co WRITE_GDAL_TAGS=NO -r near -ovr NONE"
                << " -srcwin " << x << ' ' << y << ' ' << width*stride << ' ' << height*stride
                << " -outsize " << width << ' ' << height
                << " -a_srs EPSG:4326 -a_ullr " << b.west-half << ' ' << b.north+half
                << ' ' << b.east+half << ' ' << b.south-half;
        CPLStringList args(CSLTokenizeString(command.str().c_str()));
        std::unique_ptr<GDALTranslateOptions, decltype(&GDALTranslateOptionsFree)> opts(
            GDALTranslateOptionsNew(args.List(), nullptr), &GDALTranslateOptionsFree);
        if (!opts) return false;
        auto output = GDALTranslate(platform::narrow(target).c_str(), &grid, opts.get(), nullptr);
        if (!output || GDALClose(output) != CE_None) return false;
        const auto reopened = open(target);
        return reopened && aligned(*reopened, tile);
    }

private:
    void transfer(const GebcoWindow& tile, std::string_view url, const fs::path& target, std::stop_token stop) {
        const bool types = url == tile.url(true);
        if (!types && url != tile.url(false)) throw std::logic_error("Unexpected GEBCO request");
        prepare(types, stop);
        if (stop.stop_requested()) return;
        auto& global = types ? codes_ : world_;
        if (global) {
            if (extract(*global, tile, target)) return;
            fs::remove(target);
        }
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
    PackGebco(const fs::path& cache, ReliefDownload network, std::size_t requests = 0)
        : scratch_(cache), network_(std::move(network)),
          native_(requests ? cache / worldReliefCacheDirectory / "full.grid" : fs::path{}),
          bulkTypes_(requests >= 8192) {}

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
