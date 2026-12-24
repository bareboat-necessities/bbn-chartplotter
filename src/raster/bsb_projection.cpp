/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_projection.hpp"
#include "core/coordinates.hpp"

#include <cpl_string.h>
#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <string_view>
#include <vector>

namespace chart::bsb {
namespace {

constexpr double earthRadius = 6'378'137.0;
constexpr double flattening = 1 / 298.257223563;

// The norm bounds the largest singular value of the source affine grid.
// Web Mercator stretches WGS84 ellipsoidal northings at least as much as
// eastings, and the scale of Mercator variant B is at most 1.
double samplingFloor(const std::array<double, 6>& calibration) {
    const auto largestScale = std::hypot(std::hypot(calibration[1], calibration[2]),
                                         std::hypot(calibration[4], calibration[5]));
    const auto area = std::abs(calibration[1] * calibration[5] - calibration[2] * calibration[4]);
    const auto minimum = 0.5 * area / largestScale;
    return std::isfinite(minimum) && minimum > 0 ? minimum : 0;
}

class MercatorProjection final : public Projection {
public:
    bool fit(std::span<const Reference> references) {
        // The driver centers its projection on a whole degree.
        const auto meridian = std::trunc(references.front().longitude);
        origin_ = meridian * metersPerDegree;
        std::vector<GDAL_GCP> points(references.size());
        char empty[] = "";
        double east = 0, north = 0, meanEast = 0, meanNorth = 0;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto& r = references[i];
            const auto latitude = r.latitude * (std::numbers::pi / 180);
            auto& p = points[i];
            p.pszId = p.pszInfo = empty;
            p.dfGCPPixel = r.column;
            p.dfGCPLine = r.row;
            p.dfGCPX = (r.longitude - meridian) * metersPerDegree;
            p.dfGCPY = earthRadius * std::asinh(std::tan(latitude)) - correction(std::sin(latitude));
            east = std::max(east, std::abs(p.dfGCPX));
            north = std::max(north, std::abs(p.dfGCPY));
            meanEast += p.dfGCPX / static_cast<double>(points.size());
            meanNorth += p.dfGCPY / static_cast<double>(points.size());
        }
        const auto count = static_cast<int>(points.size());
        std::array<double, 6> calibration;
        if (GDALGCPsToGeoTransform(count, points.data(), calibration.data(), false)) {
            if (!GDALInvGeoTransform(calibration.data(), inverse_.data())) return false;
            minimum_ = samplingFloor(calibration);
            // An unrotated sheet fits with a shear of a few units in the last
            // place. Remove it to keep the source axes exactly separable.
            if (std::abs(inverse_[2]) * north <= 1e-8 && std::abs(inverse_[4]) * east <= 1e-8) {
                inverse_[0] += inverse_[2] * meanNorth;
                inverse_[3] += inverse_[4] * meanEast;
                inverse_[2] = inverse_[4] = 0;
            }
            return true;
        }
        // References rounded to whole pixels can exceed the tolerance of the
        // affine fit. GDAL then uses a polynomial.
        polynomial_.reset(GDALCreateGCPTransformer(count, points.data(), 0, false));
        return polynomial_ != nullptr;
    }

    bool points(std::span<double> x, std::span<double> y, std::span<int> valid) const override {
        for (std::size_t i = 0; i < x.size(); ++i) {
            x[i] = easting(x[i]);
            y[i] = northing(y[i]);
        }
        return finish(x, y, valid);
    }

    bool scanline(std::span<double> x, std::span<double> y, std::span<int> valid) const override {
        const auto north = northing(y.front());
        if (polynomial_) {
            for (auto& value : x) value = easting(value);
            std::ranges::fill(y, north);
            return finish(x, y, valid);
        }
        const auto column = inverse_[0] + north * inverse_[2], row = inverse_[3] + north * inverse_[5];
        const auto count = x.size();
        auto* const u = x.data();
        auto* const v = y.data();
        for (std::size_t i = 0; i < count; ++i) {
            const auto east = easting(u[i]);
            u[i] = column + east * inverse_[1];
            v[i] = row + east * inverse_[4];
        }
        std::ranges::fill(valid, 1);
        return true;
    }

    bool separable() const override { return !polynomial_ && !inverse_[2] && !inverse_[4]; }

private:
    struct DestroyPolynomial {
        void operator()(void* transformer) const { GDALDestroyGCPTransformer(transformer); }
    };

    // Ellipsoidal northing minus the spherical one.
    static double correction(double sine) {
        const auto e = std::sqrt(flattening * (2 - flattening));
        return earthRadius * e * std::atanh(e * sine);
    }
    static double northing(double y) { return y - correction(std::tanh(y / earthRadius)); }

    // The nearest copy of the sheet's own world. Adding and removing this
    // constant rounds to a whole number without a library call.
    double easting(double x) const {
        constexpr double round = 0x1.8p52;
        const auto distance = x - origin_;
        const auto worlds = (distance * (1 / worldWidth) + round) - round;
        return distance - worlds * worldWidth;
    }

    bool finish(std::span<double> x, std::span<double> y, std::span<int> valid) const {
        if (polynomial_) {
            return GDALGCPTransform(polynomial_.get(), true, static_cast<int>(x.size()), x.data(), y.data(), nullptr,
                                    valid.data()) != 0;
        }
        for (std::size_t i = 0; i < x.size(); ++i) {
            const auto east = x[i], north = y[i];
            x[i] = inverse_[0] + east * inverse_[1] + north * inverse_[2];
            y[i] = inverse_[3] + east * inverse_[4] + north * inverse_[5];
        }
        std::ranges::fill(valid, 1);
        return true;
    }

    double origin_{};
    std::array<double, 6> inverse_{};
    std::unique_ptr<void, DestroyPolynomial> polynomial_;
};

struct MercatorSampling {
    double branchCut;
    double minimumMetresPerPixel;
};

std::optional<MercatorSampling> mercatorSampling(GDALDataset& dataset, const OGRSpatialReference& reference) {
    const auto* projection = reference.GetAttrValue("PROJECTION");
    if (!projection) return {};
    const std::string_view method(projection);
    if (method != SRS_PT_MERCATOR_1SP && method != SRS_PT_MERCATOR_2SP) return {};
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    if (!reference.IsSameGeogCS(&wgs84)) return {};
    std::array<double, 6> calibration;
    if (dataset.GetGeoTransform(calibration.data()) != CE_None) return {};
    const auto meridian = reference.GetNormProjParm(SRS_PP_CENTRAL_MERIDIAN, 0);
    const auto projectionScale = method == SRS_PT_MERCATOR_1SP ? reference.GetNormProjParm(SRS_PP_SCALE_FACTOR, 1) : 1;
    const auto minimum = samplingFloor(calibration) * reference.GetLinearUnits() / projectionScale;
    if (!std::isfinite(meridian) || !std::isfinite(minimum) || minimum <= 0) return {};
    return MercatorSampling{std::remainder(meridian + 180.0, 360.0) * metersPerDegree, minimum};
}

// Both projections have affine easting and constant northing along each
// scanline. The inverse GeoTransform remains affine even for rotated charts.
// Keep GDAL's exact choice for points next to a source texel or raster edge.
bool transformMercatorScanline(void* transformer, double branchCut, std::span<double> x, std::span<double> y,
                               std::span<int> valid) {
    if (x.size() < 16 || (x.front() <= branchCut && branchCut <= x.back())) return false;
    const auto middle = x.size() / 2;
    const auto last = x.size() - 1;
    std::array sx{x.front(), x[middle], x.back()};
    std::array sy{y.front(), y[middle], y.back()};
    std::array<int, 3> success{};
    if (!GDALGenImgProjTransform(transformer, true, sx.size(), sx.data(), sy.data(), nullptr, success.data()) ||
        !std::ranges::all_of(success, [](int value) { return value != 0; })) return false;
    const auto span = x.back() - x.front();
    if (!(span > 0)) return false;
    const auto slopeX = (sx.back() - sx.front()) / span;
    const auto slopeY = (sy.back() - sy.front()) / span;
    const auto firstX = x.front();
    const auto offset = x[middle] - firstX;
    constexpr double precision = 1e-7;
    if (!(std::abs(sx.front() + offset * slopeX - sx[1]) < precision &&
          std::abs(sy.front() + offset * slopeY - sy[1]) < precision)) return false;
    const auto nearPixelEdge = [](double coordinate) {
        constexpr double guard = 1e-6;
        return std::abs(coordinate - std::round(coordinate)) <= guard;
    };
    if (nearPixelEdge(sy.front()) && nearPixelEdge(sy.back()) &&
        std::round(sy.front()) == std::round(sy.back())) return false;
    for (std::size_t i = 0; i <= last; ++i) {
        const auto distance = x[i] - firstX;
        const auto column = sx.front() + distance * slopeX;
        const auto row = sy.front() + distance * slopeY;
        if (nearPixelEdge(column) || nearPixelEdge(row)) {
            if (!GDALGenImgProjTransform(transformer, true, 1, &x[i], &y[i], nullptr, &valid[i])) valid[i] = 0;
            continue;
        }
        x[i] = column;
        y[i] = row;
        valid[i] = 1;
    }
    return true;
}

class DatasetProjection final : public Projection {
public:
    explicit DatasetProjection(GDALDataset& dataset) {
        const auto* reference = dataset.GetSpatialRef() ? dataset.GetSpatialRef() : dataset.GetGCPSpatialRef();
        if (!reference || !reference->IsProjected()) return;
        CPLStringList options;
        options.SetNameValue("DST_SRS", "EPSG:3857");
        transformer_.reset(GDALCreateGenImgProjTransformer2(&dataset, nullptr, options.List()));
        if (!transformer_) return;
        if (const auto sampling = mercatorSampling(dataset, *reference)) {
            branchCut_ = sampling->branchCut;
            minimum_ = sampling->minimumMetresPerPixel;
        }
    }
    bool valid() const { return transformer_ != nullptr; }

    bool points(std::span<double> x, std::span<double> y, std::span<int> valid) const override {
        return GDALGenImgProjTransform(transformer_.get(), true, static_cast<int>(x.size()), x.data(), y.data(),
                                       nullptr, valid.data()) != 0;
    }
    bool scanline(std::span<double> x, std::span<double> y, std::span<int> valid) const override {
        return (branchCut_ && transformMercatorScanline(transformer_.get(), *branchCut_, x, y, valid)) ||
            points(x, y, valid);
    }

private:
    struct DestroyTransformer {
        void operator()(void* transformer) const { GDALDestroyGenImgProjTransformer(transformer); }
    };
    std::unique_ptr<void, DestroyTransformer> transformer_;
    std::optional<double> branchCut_;
};

} // namespace

int Projection::transform(void* projection, int toSource, int count, double* x, double* y, double*, int* valid) {
    if (!toSource || count < 0) return false;
    const auto n = static_cast<std::size_t>(count);
    return static_cast<const Projection*>(projection)->points({x, n}, {y, n}, {valid, n});
}

std::unique_ptr<Projection> mercatorProjection(std::span<const Reference> references) {
    // Leave sheets with few references or a wrapped longitude to the driver.
    if (references.size() < 4) return {};
    const auto [west, east] = std::ranges::minmax(references, {}, &Reference::longitude);
    if (!(west.longitude >= -180 && east.longitude <= 180 && east.longitude - west.longitude < 180) ||
        !std::ranges::all_of(references, [](const Reference& r) {
            return std::abs(r.latitude) < 89 && std::isfinite(r.longitude + r.column + r.row);
        })) return {};
    auto projection = std::make_unique<MercatorProjection>();
    return projection->fit(references) ? std::move(projection) : nullptr;
}

std::unique_ptr<Projection> datasetProjection(GDALDataset& dataset) {
    auto projection = std::make_unique<DatasetProjection>(dataset);
    return projection->valid() ? std::move(projection) : nullptr;
}

} // namespace chart::bsb
