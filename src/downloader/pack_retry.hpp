// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "downloader/http_fetch.hpp"
#include <chrono>
#include <thread>

namespace chart {
// Background export only. Delay the affected provider, leaving other
// transfers alone. Parsing, validation and permanent HTTP errors propagate.
template<class Request, class Wait>
auto packRequest(Request request, Wait wait) {
    using namespace std::chrono_literals;
    for (auto delay : {60s,180s}) {
        try { return request(); }
        catch (const RetryableDownloadError&) { wait(delay); }
    }
    return request();
}

template<class Request>
auto packRequest(Request request) {
    return packRequest(request,[](auto delay) { std::this_thread::sleep_for(delay); });
}

// For a picture that somebody waits for. NOAA's server never answers some
// requests, but often answers the same one at once when asked again. At other
// times it is slow, so later attempts wait longer.
template<class Request>
auto promptRequest(Request request) {
    for (const long seconds : {6L,6L,12L,12L}) {
        try { return request(seconds); }
        catch (const StalledDownload&) {}
    }
    return request(30L);
}
}
