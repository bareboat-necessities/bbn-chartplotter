/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <gdal_priv.h>

#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>

namespace chart::terrain {

struct WorldElevationRaster {
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> data{nullptr, GDALClose};
    std::array<double, 6> projection{};
    int columns{}, rows{};
    std::optional<double> noData;

    explicit WorldElevationRaster(const std::filesystem::path& path);

    [[nodiscard]] double column(double longitude) const;
    [[nodiscard]] double row(double latitude) const;
    void read(int column, int row, int width, int height, float* output, int pitch) const;
    [[nodiscard]] bool valid(float value) const {
        return std::isfinite(value) && (!noData || value != static_cast<float>(*noData)) &&
            value >= -12000 && value <= 10000;
    }
    void verify(std::stop_token stop = {}) const;

private:
    GDALRasterBand* elevation_{};
    GDALRasterBand* mask_{};
};

} // namespace chart::terrain
