/*
  Copyright (c) 2027 Mikhail Grushinskiy
*/

#pragma once

#include <ogr_spatialref.h>

#include <memory>

namespace chart {

// Deleted, not given back with OCTDestroyCoordinateTransformation. GDAL would
// keep it for the next caller on any thread, but it uses the PROJ context of the
// thread that created it. That context is gone once the thread has ended.
using CoordinateTransform = std::unique_ptr<OGRCoordinateTransformation>;

inline CoordinateTransform coordinateTransform(const OGRSpatialReference& from, const OGRSpatialReference& to) {
    return CoordinateTransform(OGRCreateCoordinateTransformation(&from, &to));
}

} // namespace chart
