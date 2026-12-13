/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <gdal_priv.h>

#include <memory>
#include <type_traits>

namespace chart {
namespace gdal_detail {

template<typename Operation>
bool finishWrite(Operation operation) {
    CPLErrorReset();
    // GDAL 3.6 reports flush and close errors through CPL only.
    if constexpr (std::is_void_v<decltype(operation())>) {
        operation();
    } else if (operation() != CE_None) {
        return false;
    }
    return CPLGetLastErrorType() < CE_Failure;
}

} // namespace gdal_detail

inline bool finalizeGdalWrite(std::unique_ptr<GDALDataset, decltype(&GDALClose)>& dataset) {
    const bool flushed = gdal_detail::finishWrite([&] { return dataset->FlushCache(); });
    const bool closed = gdal_detail::finishWrite([&] { return GDALClose(dataset.release()); });
    return flushed && closed;
}

} // namespace chart
