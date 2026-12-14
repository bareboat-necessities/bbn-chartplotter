/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cpl_error.h>
#include <stop_token>

namespace chart {

// GDAL reports an interrupted progress callback as a failure. A viewport
// change can intentionally stop a read or warp. Match the operation's own
// token, and preserve the caller's handler for every other diagnostic.
class GdalCancellationScope {
public:
    explicit GdalCancellationScope(std::stop_token stop) : stop_(stop), handler_(handle, &stop_) {}
    GdalCancellationScope(const GdalCancellationScope&) = delete;
    GdalCancellationScope& operator=(const GdalCancellationScope&) = delete;

private:
    static void CPL_STDCALL handle(CPLErr level, CPLErrorNum code, const char* message) {
        const auto* stop = static_cast<const std::stop_token*>(CPLGetErrorHandlerUserData());
        if (level == CE_Failure && code == CPLE_UserInterrupt && stop->stop_requested()) return;
        CPLCallPreviousHandler(level, code, message);
    }

    std::stop_token stop_;
    CPLErrorHandlerPusher handler_;
};

} // namespace chart
