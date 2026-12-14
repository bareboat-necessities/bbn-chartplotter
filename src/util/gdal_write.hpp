/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <gdal_priv.h>

#include <memory>

namespace chart {

inline bool finalizeGdalWrite(std::unique_ptr<GDALDataset, decltype(&GDALClose)>& dataset) {
    CPLErrorReset();
    const bool flushed = dataset->FlushCache() == CE_None && CPLGetLastErrorType() < CE_Failure;
    CPLErrorReset();
    const bool closed = GDALClose(dataset.release()) == CE_None && CPLGetLastErrorType() < CE_Failure;
    return flushed && closed;
}

} // namespace chart
