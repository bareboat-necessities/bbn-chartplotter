/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "util/gdal_registration.hpp"

#include <gdal.h>

void chart::registerGdalDrivers() {
    static const bool registered = [] {
        GDALAllRegister();
        return true;
    }();
    (void)registered;
}
