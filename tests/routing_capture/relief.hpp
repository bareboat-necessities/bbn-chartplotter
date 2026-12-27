#pragma once
#include <filesystem>
#include <vector>
#include <memory>
#include <gdal_priv.h>
#include <cmath>
inline void writeTestRelief(const std::filesystem::path &base) {
    auto dir = base / "world-relief-v1";
    std::filesystem::create_directories(dir);
    auto path = dir / "full.grid";
    if (std::filesystem::exists(path))
        throw std::runtime_error("Expected a fresh fixture directory");
    GDALAllRegister();
    auto *driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    if (!driver)
        throw std::runtime_error("GTiff driver unavailable");
    CPLStringList opts;
    for (auto [key, value] : {std::pair{"TILED", "YES"},
                              {"BLOCKXSIZE", "1024"},
                              {"BLOCKYSIZE", "1024"},
                              {"COMPRESS", "DEFLATE"},
                              {"SPARSE_OK", "YES"},
                              {"BIGTIFF", "YES"}})
        opts.SetNameValue(key, value);
    constexpr int density = 480, w = 360 * density, h = 180 * density, n = 512;
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> data(
        driver->Create(path.string().c_str(), w, h, 1, GDT_Int16, opts.List()), GDALClose);
    double geo[6] = {-180, 1. / density, 0, 90, 0, -1. / density};
    OGRSpatialReference srs;
    if (!data || srs.importFromEPSG(4326) != OGRERR_NONE || data->SetSpatialRef(&srs) != CE_None ||
        data->SetGeoTransform(geo) != CE_None)
        throw std::runtime_error("Cannot create synthetic elevation fixture");
    std::vector<short> pixels;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            double x = (i + .5 - n / 2) / 4.8, y = (j + .5 - n / 2) / 9.6;
            double z = std::max(std::abs(x), std::abs(y));
            pixels.push_back(static_cast<short>(z < 1 ? 530 * (1 - z) : -3 - std::min(5., z - 1)));
        }
    auto b = data->GetRasterBand(1);
    if (b->SetNoDataValue(-32768) != CE_None ||
        b->RasterIO(GF_Write, w / 2 - n / 2, h / 2 - n / 2, n, n, pixels.data(), n, n, GDT_Int16, 0, 0) != CE_None)
        throw std::runtime_error("Cannot write synthetic terrain");
}
