/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <gdal_alg.h>

#include <memory>
#include <span>

class GDALDataset;

namespace chart::bsb {

// One REF record of a KAP header.
struct Reference {
    double column, row, longitude, latitude;
};

// Maps Web Mercator metres to source pixels.
class Projection {
public:
    virtual ~Projection() = default;

    // The inverse GDAL transformer interface, for GDALApproxTransform.
    static int transform(void* projection, int toSource, int count, double* x, double* y, double* z, int* valid);

    virtual bool points(std::span<double> x, std::span<double> y, std::span<int> valid) const = 0;
    // Convert consecutive points of one output row in place. Easting is within
    // one world and increases, except where the row wraps.
    virtual bool scanline(std::span<double> x, std::span<double> y, std::span<int> valid) const = 0;

    // Whether a column depends only on easting and a row only on northing.
    // GDAL's approximation of scanlines then has nothing to gain either.
    [[nodiscard]] virtual bool separable() const { return false; }

    // A conservative lower bound for useful sampling, or zero if unknown.
    [[nodiscard]] double minimumMetresPerPixel() const { return minimum_; }

protected:
    double minimum_{};
};

// Almost every published sheet is a WGS84 Mercator chart. Both projections
// then have a closed form, so opening it need not query the PROJ database.
// The calibration uses the same least-squares fit as the BSB driver. Returns
// nothing if the driver would have to interpret the references.
std::unique_ptr<Projection> mercatorProjection(std::span<const Reference> references);

// Any other calibration that GDAL can project. Returns nothing if it cannot.
std::unique_ptr<Projection> datasetProjection(GDALDataset& dataset);

} // namespace chart::bsb
