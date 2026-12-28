#pragma once
namespace chart_api::chart {
// WGS84 longitude and latitude, in decimal degrees.
struct GeoPoint {
    double longitude{};
    double latitude{};

    bool operator==(const GeoPoint&) const = default;
};

}
