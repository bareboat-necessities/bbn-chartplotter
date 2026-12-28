/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "util/gdal_registration.hpp"

#include "terrain/terrain_trace.hpp"

#include <cpl_error.h>
#include <cpl_string.h>
#include <gdal.h>
#include <ogr_spatialref.h>

#include <stdexcept>

namespace {

bool canLoadProjDatabase() {
    const CPLErrorStateBackuper previousError;
    const CPLErrorHandlerPusher quietErrors(CPLQuietErrorHandler);
    OGRSpatialReference reference;
    return reference.importFromEPSG(4326) == OGRERR_NONE;
}

void ensureProjDatabase() {
    if (canLoadProjDatabase()) return;
    // A stale PROJ_DATA setting can shadow the database shipped with the linked PROJ.
    CPLStringList paths(OSRGetPROJSearchPaths());
    paths.InsertString(0, CHART_API_PROJ_DATA_DIR);
    OSRSetPROJSearchPaths(paths.List());
    if (!canLoadProjDatabase()) {
        throw std::runtime_error("Cannot load the PROJ coordinate database (proj.db). "
                                 "Install the proj-data package or set PROJ_DATA to a compatible data directory.");
    }
}

} // namespace

void chart::registerGdalDrivers() {
    static const bool registered = [] {
        const terrain_trace::Scope trace("gdal_initialization");
        GDALAllRegister();
        ensureProjDatabase();
        return true;
    }();
    (void)registered;
}
