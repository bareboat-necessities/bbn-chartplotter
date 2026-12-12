/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/gebco_grid.hpp"

#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace chart {

std::string gebcoSubsetUrl(Bounds geographic, unsigned stride) {
    if (!geographic.valid() || geographic.west < -180 || geographic.east > 180 ||
        geographic.south < -90 || geographic.north > 90 || stride == 0 || stride > 1024) {
        throw std::invalid_argument("Invalid GEBCO grid subset");
    }
    std::ostringstream url;
    url.imbue(std::locale::classic());
    url << "https://dap.ceda.ac.uk/thredds/ncss/grid/bodc/gebco/global/gebco_2026/"
           "ice_surface_elevation/netcdf/GEBCO_2026.nc?var=elevation"
        << std::fixed << std::setprecision(9)
        << "&north=" << geographic.north << "&south=" << geographic.south
        << "&west=" << geographic.west << "&east=" << geographic.east
        << "&horizStride=" << stride << "&accept=netcdf";
    return url.str();
}

} // namespace chart
