/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/http_fetch.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace chart {
namespace {

namespace fs = std::filesystem;

struct DownloadSink {
    const fs::path& destination;
    std::uint64_t limit;
    bool append;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file{nullptr, std::fclose};
    std::uint64_t bytes{};
    int openError{};
    bool exceeded{};
};

std::size_t writeDownload(char* buffer, std::size_t size, std::size_t count, void* user) {
    auto& sink = *static_cast<DownloadSink*>(user);
    if (size == 0) return 0;
    if (count > (sink.limit - sink.bytes) / size) {
        sink.exceeded = true;
        return 0;
    }
    // A 304 response must not allocate a destination, even on a full disk.
    if (!sink.file) {
        sink.file.reset(std::fopen(sink.destination.c_str(), sink.append ? "ab" : "wb"));
        if (!sink.file) {
            sink.openError = errno;
            return 0;
        }
    }
    const auto written = std::fwrite(buffer, 1, size * count, sink.file.get());
    sink.bytes += written;
    return written;
}

std::string_view trimHeader(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ')) {
        value.remove_suffix(1);
    }
    return value;
}

bool headerNamed(std::string_view line, std::string_view name) {
    return line.size() > name.size() && line[name.size()] == ':' &&
           std::ranges::equal(line.substr(0, name.size()), name, [](char left, char right) {
               return std::tolower(static_cast<unsigned char>(left)) == right;
           });
}

std::size_t readHeader(char* buffer, std::size_t size, std::size_t count, void* user) {
    auto& result = *static_cast<HttpFetchResult*>(user);
    const std::string_view line(buffer, size * count);
    if (line.starts_with("HTTP/")) {
        // Redirects and interim responses each start a new header block.
        result.validator = {};
    } else if (headerNamed(line, "etag")) {
        result.validator.etag = trimHeader(line.substr(5));
    } else if (headerNamed(line, "last-modified")) {
        result.validator.lastModified = trimHeader(line.substr(14));
    }
    return size * count;
}

} // namespace

void fetchHttps(const std::string& url, const fs::path& destination, std::uint64_t limit, std::stop_token stop,
               const HttpFetchOptions& options, HttpFetchResult& outcome) {
    if (stop.stop_requested()) {
        throw std::runtime_error("HTTPS download canceled");
    }
    static const auto curlStatus = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curlStatus != CURLE_OK) {
        throw std::runtime_error("Cannot initialize libcurl");
    }
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> transfer(curl_easy_init(), curl_easy_cleanup);
    if (!transfer) {
        throw std::runtime_error("Cannot allocate HTTPS download");
    }
    if (options.resumeFrom != 0 && options.resumeFrom >= limit) {
        throw std::runtime_error("Partial HTTPS download exceeds the size limit");
    }
    std::array<char, CURL_ERROR_SIZE> error{};
    DownloadSink sink{destination, limit - options.resumeFrom, options.resumeFrom != 0};
    outcome = {};
    curl_easy_setopt(transfer.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(transfer.get(), CURLOPT_ERRORBUFFER, error.data());
    curl_easy_setopt(transfer.get(), CURLOPT_USERAGENT, "chart-experiment3/1.0");
    curl_easy_setopt(transfer.get(), CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(transfer.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(transfer.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(transfer.get(), CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(transfer.get(), CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(transfer.get(), CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(transfer.get(), CURLOPT_TIMEOUT, options.timeoutSeconds);
    if (options.lowSpeedSeconds > 0) {
        curl_easy_setopt(transfer.get(), CURLOPT_LOW_SPEED_TIME, options.lowSpeedSeconds);
        curl_easy_setopt(transfer.get(), CURLOPT_LOW_SPEED_LIMIT, 512L);
    }
    curl_easy_setopt(transfer.get(), CURLOPT_NOSIGNAL, 1L);
    // A resumed range must continue the stored bytes exactly, so ask for no content coding.
    if (options.resumeFrom == 0) curl_easy_setopt(transfer.get(), CURLOPT_ACCEPT_ENCODING, "");
    if (options.headersOnly) curl_easy_setopt(transfer.get(), CURLOPT_NOBODY, 1L);
    else curl_easy_setopt(transfer.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(sink.limit));
    curl_easy_setopt(transfer.get(), CURLOPT_WRITEFUNCTION, writeDownload);
    curl_easy_setopt(transfer.get(), CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(transfer.get(), CURLOPT_HEADERFUNCTION, readHeader);
    curl_easy_setopt(transfer.get(), CURLOPT_HEADERDATA, &outcome);
    curl_slist* list = nullptr;
    const auto append = [&](const std::string& header) {
        if (auto* next = curl_slist_append(list, header.c_str())) list = next;
        else throw std::runtime_error("Cannot prepare HTTPS download headers");
    };
    const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(nullptr, curl_slist_free_all);
    try {
        if (options.accept) append(options.accept);
        if (options.resumeFrom > 0) {
            curl_easy_setopt(transfer.get(), CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(options.resumeFrom));
            if (!options.ifRange.empty()) append("If-Range: " + options.ifRange);
        }
        if (!options.unless.etag.empty()) append("If-None-Match: " + options.unless.etag);
        if (!options.unless.lastModified.empty()) append("If-Modified-Since: " + options.unless.lastModified);
    } catch (...) {
        curl_slist_free_all(list);
        throw;
    }
    const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> requestHeaders(list, curl_slist_free_all);
    if (list) curl_easy_setopt(transfer.get(), CURLOPT_HTTPHEADER, list);
    // Reuse DNS and HTTPS connections on each download worker. Waking the
    // multi handle interrupts a stalled transfer when the viewport moves or closes.
    thread_local const std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> client(
        curl_multi_init(), curl_multi_cleanup);
    if (!client || curl_multi_add_handle(client.get(), transfer.get()) != CURLM_OK) {
        throw std::runtime_error("Cannot start HTTPS download");
    }
    const auto detach = [&](CURL* handle) { curl_multi_remove_handle(client.get(), handle); };
    const std::unique_ptr<CURL, decltype(detach)> active(transfer.get(), detach);
    const std::stop_callback wake(stop, [handle = client.get()] { curl_multi_wakeup(handle); });
    int pending{};
    CURLMcode polled = CURLM_OK;
    const auto record = [&] {
        curl_easy_getinfo(transfer.get(), CURLINFO_RESPONSE_CODE, &outcome.status);
        outcome.bytes = sink.bytes;
        curl_off_t contentLength{};
        if (curl_easy_getinfo(transfer.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &contentLength) == CURLE_OK &&
            contentLength > 0) outcome.contentLength = static_cast<std::uint64_t>(contentLength);
        if (sink.file) std::fflush(sink.file.get());
    };
    while (!stop.stop_requested()) {
        polled = curl_multi_perform(client.get(), &pending);
        if (polled != CURLM_OK || pending == 0) break;
        polled = curl_multi_poll(client.get(), nullptr, 0, 1000, nullptr);
        if (polled != CURLM_OK) break;
    }
    record();
    if (stop.stop_requested()) throw std::runtime_error("HTTPS download canceled");
    if (polled != CURLM_OK) {
        throw std::runtime_error(std::string("Cannot poll HTTPS download: ") + curl_multi_strerror(polled));
    }
    int messages{};
    const auto* result = curl_multi_info_read(client.get(), &messages);
    const auto status = result && result->msg == CURLMSG_DONE ? result->data.result : CURLE_RECV_ERROR;
    if (sink.openError) throw std::system_error(sink.openError, std::generic_category(), "Open HTTPS download file");
    if (sink.exceeded || status == CURLE_FILESIZE_EXCEEDED) {
        const auto amount = outcome.contentLength ? std::to_string(outcome.contentLength) + " bytes" : "more space";
        throw std::runtime_error("HTTPS download requires " + amount + ", with a " +
                                 std::to_string(sink.limit) + " byte transfer limit: " + url);
    }
    if (status != CURLE_OK) {
        const char* detail = error[0] ? error.data() : curl_easy_strerror(status);
        throw std::runtime_error("Cannot download " + url + ": " + detail);
    }
    if (options.resumeFrom > 0 && outcome.status != 206 && outcome.status != 304) {
        throw std::runtime_error("HTTPS server did not continue the partial download: " + url);
    }
    if (!options.headersOnly && outcome.status != 304 &&
        (!sink.file || std::fclose(sink.file.release()) != 0 || sink.bytes == 0)) {
        throw std::runtime_error("HTTPS download is empty or could not be saved: " + url);
    }
}

void fetchHttps(const std::string& url, const fs::path& destination, std::uint64_t limit, std::stop_token stop,
               long timeoutSeconds, const char* accept) {
    HttpFetchOptions options;
    options.timeoutSeconds = timeoutSeconds;
    options.accept = accept;
    HttpFetchResult result;
    fetchHttps(url, destination, limit, stop, options, result);
}

std::uint64_t httpsFileSize(const std::string& url, std::stop_token stop) {
    HttpFetchOptions options;
    options.timeoutSeconds = 15;
    options.headersOnly = true;
    HttpFetchResult result;
    fetchHttps(url, {}, 1, stop, options, result);
    return result.contentLength;
}

fs::path httpValidatorFile(const fs::path& file) {
    auto result = file;
    result += ".validator";
    return result;
}

HttpValidator readHttpValidator(const fs::path& file) {
    std::ifstream input(file);
    HttpValidator validator;
    std::getline(input, validator.etag);
    std::getline(input, validator.lastModified);
    // Header values never span lines; anything else is a damaged file.
    const auto safe = [](const std::string& value) {
        return value.size() < 256 && std::ranges::none_of(value, [](char c) { return c == '\r' || c == '\0'; });
    };
    return safe(validator.etag) && safe(validator.lastModified) ? validator : HttpValidator{};
}

void writeHttpValidator(const fs::path& file, const HttpValidator& validator) {
    std::error_code error;
    if (validator.empty()) {
        fs::remove(file, error);
        return;
    }
    auto partial = file;
    partial += ".new";
    {
        std::ofstream output(partial, std::ios::trunc);
        output << validator.etag << '\n' << validator.lastModified << '\n';
        if (!output) return;
    }
    fs::rename(partial, file, error);
}

} // namespace chart
