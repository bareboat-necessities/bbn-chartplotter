#pragma once
namespace bbn::chart {
// WGS84 longitude and latitude, in decimal degrees.
struct GeoPoint {
    double longitude{};
    double latitude{};

    bool operator==(const GeoPoint&) const = default;
};

}
