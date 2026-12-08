#pragma once

#include "relief/relief_mesh.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

namespace chart {

// Charted observations of one cell, in the same local copy of Web Mercator
// as its relief rasters.
struct EncReliefObservations {
    std::vector<ReliefControl> controls;
    std::vector<ReliefContourSegment> shorelines;
    // Polygonal M_COVR coverage with no-data polygons subtracted.
    std::vector<unsigned char> coverageWkb;
    // LNDARE polygons define the land footprint, independently of elevation.
    std::vector<unsigned char> landWkb;
    // DEPARE and DRGARE polygons define charted water, including drying areas.
    std::vector<unsigned char> waterWkb;
};

class EncReliefData {
public:
    explicit EncReliefData(EncReliefObservations observations = {});
    // Observations in a prepared cache file are read only when first used, so
    // a relief mesh already stored for the same snapshot never needs them.
    static EncReliefData stored(std::filesystem::path file);

    // Throws std::runtime_error if stored observations can no longer be read.
    [[nodiscard]] const EncReliefObservations& observations() const;

    std::vector<ReliefRaster> rasters;
    // Names this prepared snapshot of the cell, so relief meshes built from
    // it can be cached. Empty when the data has no stable source.
    std::string cacheKey{};

private:
    struct Source;
    std::shared_ptr<Source> source_;
};

// The charted terrain rasters supply interpolated detail. Observations and
// contour segments also remain available at their original chart positions.
std::optional<EncReliefData> prepareEncRelief(const std::filesystem::path& cacheDirectory,
                                              std::string_view cell, const EncSource& source,
                                              std::stop_token stop = {});
std::optional<EncReliefData> prepareEncRelief(const std::filesystem::path& cacheDirectory,
                                              std::string_view cell, std::stop_token stop = {});

} // namespace chart
