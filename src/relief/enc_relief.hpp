/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_mesh.hpp"

#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

class GDALDataset;

namespace chart {

class ResourceManager;
class DatasetGeneration;

// The vertical datums of one ENC cell's depths and drying heights.
struct EncReliefDatums {
    // Indexed by ReliefControl::datum. The first entry is the cell's sounding
    // datum, DSPM_SDAT in its DSID record; M_SDAT areas with another VERDAT
    // add entries. Heights datums (DSPM_VDAT, M_VDAT) do not apply to
    // soundings, contours, depth areas or drying heights.
    std::vector<VerticalDatum> soundings;
    // The charted depth raster's datum: unknown when the cell mixes datums.
    VerticalDatum depthRaster;
    // One reference for each independently masked normalized depth surface.
    // The array order is its file number in the prepared partition.
    std::vector<VerticalDatum> depthSurfaces;
    std::string edition;      // DSID_EDTN.DSID_UPDN and the update date.
    std::uint32_t areas{};    // M_SDAT areas read.

    bool operator==(const EncReliefDatums&) const = default;
};

struct ReliefDatumRegionStorage {
    // Polygon including holes, in the same Web Mercator copy as the controls.
    std::vector<unsigned char> wkb;
    // Empty when this portion's sounding datum is unknown or conflicting.
    VerticalDatum datum;
    // Ordinal of its source metadata record, when attribution is unique.
    std::uint64_t sourceOrdinal{std::numeric_limits<std::uint64_t>::max()};
};

// In the same local copy of Web Mercator as the relief rasters.
struct EncReliefObservations {
    // Original chart values in their own datums (see EncReliefDatums).
    std::vector<ReliefControl> controls;
    std::vector<ReliefContourSegment> shorelines;
    // Polygonal M_COVR coverage with no-data polygons subtracted.
    std::vector<unsigned char> coverageWkb;
    // LNDARE polygons define the land footprint, independently of elevation.
    std::vector<unsigned char> landWkb;
    // DEPARE and DRGARE polygons define charted water, including drying areas.
    std::vector<unsigned char> waterWkb;
    std::vector<ReliefDatumRegionStorage> datumRegions;
};

class EncReliefData {
public:
    explicit EncReliefData(EncReliefObservations observations = {});
    // Observations are read from the file on first use.
    static EncReliefData stored(std::filesystem::path file);

    // Throws std::runtime_error if stored observations cannot be read.
    [[nodiscard]] const EncReliefObservations& observations() const;
    void manageResources(std::shared_ptr<ResourceManager> resources);

    std::vector<ReliefRaster> rasters;
    // Available without reading the observations.
    EncReliefDatums datums;
    // The cell, for provenance.
    std::string name{};
    // Names this prepared snapshot of the cell, so relief meshes built from
    // it can be cached. Empty when the data has no stable source.
    std::string cacheKey{};
    // Held through mesh preparation and the lifetime of cached inputs.
    std::shared_ptr<const DatasetGeneration> generation{};

private:
    struct Source;
    std::shared_ptr<Source> source_;
};

// The charted terrain rasters supply interpolated detail. Observations and
// contour segments also remain available at their original chart positions.
std::optional<EncReliefData> prepareEncRelief(const std::filesystem::path& cacheDirectory,
    std::string_view cell, std::shared_ptr<const DatasetGeneration> generation, Bounds partition,
    std::stop_token stop = {}, std::shared_ptr<ResourceManager> resources = {});

// Compatibility for builds with the feature database disabled and callers
// that explicitly provide an unmanaged source.
std::optional<EncReliefData> prepareEncRelief(const std::filesystem::path& cacheDirectory,
                                              std::string_view cell, const EncSource& source,
                                              std::stop_token stop = {},
                                              std::shared_ptr<ResourceManager> resources = {});
std::optional<EncReliefData> prepareEncRelief(const std::filesystem::path& cacheDirectory,
                                              std::string_view cell, std::stop_token stop = {},
                                              std::shared_ptr<ResourceManager> resources = {});

// The sounding datums an opened S-57 cell declares (DSID and M_SDAT) and,
// for each geographic position (x longitude, y latitude), the index into
// EncReliefDatums::soundings of the datum there.
EncReliefDatums readEncSoundingDatums(GDALDataset& cell, std::string_view name,
                                      std::span<const Point> positions = {},
                                      std::vector<std::uint16_t>* indices = nullptr);

} // namespace chart
