/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "downloader/http_fetch.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;

// The pointer has a trivial destructor. Only an ordinary stack scope owns
// the curl connection pool on Windows.
thread_local HttpFetchSession* httpSession{};
using MultiHandle = std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)>;

struct DownloadSink {
    std::FILE* file;
    std::uint64_t limit;
    std::uint64_t bytes{};
    int error{};
    fs::path directory;
    std::error_code spaceError;
    const HttpFetchOptions* options{};
};

std::size_t writeDownload(char* buffer, std::size_t size, std::size_t count, void* user) {
    auto& sink = *static_cast<DownloadSink*>(user);
    if (size == 0 || count > (sink.limit - sink.bytes) / size) {
        return 0;
    }
    const auto requested = size * count;
    if (requested && !sink.directory.empty()) {
        const auto available = fs::space(sink.directory, sink.spaceError).available;
        if (!sink.spaceError && available < sink.limit) sink.spaceError = std::make_error_code(std::errc::no_space_on_device);
        sink.directory.clear();
        if (sink.spaceError) return 0;
    }
    const auto written = std::fwrite(buffer, 1, requested, sink.file);
    if (written != requested && std::ferror(sink.file)) sink.error = errno;
    sink.bytes += written;
    if (written && sink.options->onWrite) {
        try {
            sink.options->onWrite(buffer, written);
        } catch (...) {
            // Exceptions must not escape the C callback.
            sink.error = EIO;
            return 0;
        }
    }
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
        result.contentRange.clear();
    } else if (headerNamed(line, "content-range")) {
        if (!result.contentRange.empty()) result.contentRange = "invalid";
        else result.contentRange = trimHeader(line.substr(14));
    } else if (headerNamed(line, "etag")) {
        result.validator.etag = trimHeader(line.substr(5));
    } else if (headerNamed(line, "last-modified")) {
        result.validator.lastModified = trimHeader(line.substr(14));
    }
    return size * count;
}

bool retryableDownload(CURLcode error, long status) {
    if (error == CURLE_HTTP_RETURNED_ERROR) {
        return status == 408 || status == 425 || status == 429 || (status >= 500 && status <= 599);
    }
    switch (error) {
        case CURLE_COULDNT_RESOLVE_PROXY:
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_CONNECT:
        case CURLE_OPERATION_TIMEDOUT:
        case CURLE_PARTIAL_FILE:
        case CURLE_GOT_NOTHING:
        case CURLE_SEND_ERROR:
        case CURLE_RECV_ERROR:
        case CURLE_HTTP2:
        case CURLE_HTTP2_STREAM:
            return true;
        default: return false;
    }
}

} // namespace

HttpFetchSession::HttpFetchSession() noexcept : previous_(std::exchange(httpSession, this)) {}

HttpFetchSession::~HttpFetchSession() {
    httpSession = previous_;
    if (handle_) curl_multi_cleanup(static_cast<CURLM*>(handle_));
}

void fetchHttps(const std::string& url, const fs::path& destination, std::uint64_t limit, std::stop_token stop,
               const HttpFetchOptions& options, HttpFetchResult& outcome) {
    outcome = {};
    if (stop.stop_requested()) {
        throw DownloadCanceled{};
    }
    static const auto curlStatus = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curlStatus != CURLE_OK) {
        throw std::runtime_error("Cannot initialize libcurl");
    }
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> transfer(curl_easy_init(), curl_easy_cleanup);
    if (!transfer) {
        throw std::runtime_error("Cannot allocate download");
    }
    if (options.resumeFrom >= limit) {
        throw std::runtime_error("Partial download exceeds the size limit");
    }
    if (options.resumeFrom > 0 && !options.range.empty()) {
        throw std::invalid_argument("Cannot resume a download and request explicit byte ranges");
    }
    if (destination.has_parent_path()) fs::create_directories(destination.parent_path());
    // Curl still delivers small callbacks even with a large receive buffer.
    // Coalesce sequential writes, with a bounded buffer that outlives fclose.
    const auto bufferSize = std::clamp(options.receiveBufferBytes, 0L, 128L << 10);
    std::unique_ptr<char[]> buffer;
    if (bufferSize && limit >= static_cast<std::uint64_t>(bufferSize))
        buffer = std::make_unique_for_overwrite<char[]>(bufferSize);
    const auto closeFile = [](std::FILE* handle) { std::fclose(handle); };
    std::unique_ptr<std::FILE, decltype(closeFile)> file(
        chart::platform::openStream(destination, options.resumeFrom > 0 ? "ab" : "wb"), closeFile);
    if (!file) {
        throw std::system_error(errno, std::generic_category(), "Open download file " + destination.string());
    }
    if (buffer)
        (void)std::setvbuf(file.get(), buffer.get(), _IOFBF, bufferSize);
    std::array<char, CURL_ERROR_SIZE> error{};
    DownloadSink sink{.file = file.get(), .limit = limit - options.resumeFrom, .directory = {}, .spaceError = {}, .options = &options};
    if (options.checkPayloadSpace) {
        sink.directory = destination.parent_path();
        if (sink.directory.empty()) sink.directory = ".";
    }
    curl_easy_setopt(transfer.get(), CURLOPT_URL, url.c_str());
#ifdef _WIN32
    if (const auto* certificate = std::getenv("CURL_CA_BUNDLE"); certificate && *certificate)
        curl_easy_setopt(transfer.get(), CURLOPT_CAINFO, certificate);
#ifdef CURLSSLOPT_REVOKE_BEST_EFFORT
    // Schannel checks certificate revocation. Do not fail when the revocation
    // servers are unreachable, as on filtered marina and satellite links.
    curl_easy_setopt(transfer.get(), CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_REVOKE_BEST_EFFORT));
#endif
#endif
    curl_easy_setopt(transfer.get(), CURLOPT_ERRORBUFFER, error.data());
    static const std::string userAgent = std::string("curl/") + curl_version_info(CURLVERSION_NOW)->version;
    curl_easy_setopt(transfer.get(), CURLOPT_USERAGENT, userAgent.c_str());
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
    if (options.closeStalled) {
        curl_easy_setopt(transfer.get(), CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
    }
    if (options.receiveBufferBytes > 0) {
        curl_easy_setopt(transfer.get(), CURLOPT_BUFFERSIZE, options.receiveBufferBytes);
    }
    const bool identity = options.identityEncoding || options.resumeFrom > 0 || !options.range.empty();
    curl_easy_setopt(transfer.get(), CURLOPT_ACCEPT_ENCODING, identity ? "identity" : "");
    if (identity) curl_easy_setopt(transfer.get(), CURLOPT_HTTP_CONTENT_DECODING, 0L);
    curl_easy_setopt(transfer.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(sink.limit));
    curl_easy_setopt(transfer.get(), CURLOPT_WRITEFUNCTION, writeDownload);
    curl_easy_setopt(transfer.get(), CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(transfer.get(), CURLOPT_HEADERFUNCTION, readHeader);
    curl_easy_setopt(transfer.get(), CURLOPT_HEADERDATA, &outcome);
    if (!options.range.empty()) curl_easy_setopt(transfer.get(), CURLOPT_RANGE, options.range.c_str());
    curl_slist* list = nullptr;
    const auto append = [&](const std::string& header) {
        if (auto* next = curl_slist_append(list, header.c_str())) list = next;
        else throw std::runtime_error("Cannot prepare download headers");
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
    // Reuse DNS and HTTPS connections in the explicitly owned worker cache.
    // A Windows thread-local owning destructor can run under the DLL loader
    // lock: curl_multi_cleanup then waits for networking threads that need
    // that same lock to exit. Unscoped Windows calls instead own one handle
    // for the duration of the request. Preserve the existing Linux fallback.
    CURLM* client{};
#ifdef _WIN32
    MultiHandle perRequest(nullptr, curl_multi_cleanup);
#endif
    if (httpSession) {
        if (!httpSession->handle_) httpSession->handle_ = curl_multi_init();
        client = static_cast<CURLM*>(httpSession->handle_);
    } else {
#ifdef _WIN32
        perRequest.reset(curl_multi_init());
        client = perRequest.get();
#else
        thread_local const MultiHandle connectionCache(curl_multi_init(), curl_multi_cleanup);
        client = connectionCache.get();
#endif
    }
    if (!client || curl_multi_add_handle(client, transfer.get()) != CURLM_OK) {
        throw std::runtime_error("Cannot start download");
    }
    const auto detach = [&](CURL* handle) { curl_multi_remove_handle(client, handle); };
    const std::unique_ptr<CURL, decltype(detach)> active(transfer.get(), detach);
    // Waking the multi handle interrupts a stalled transfer when the viewport
    // moves or closes; the callback and easy handle detach before cleanup.
    const std::stop_callback wake(stop, [client] { curl_multi_wakeup(client); });
    int pending{};
    CURLMcode polled = CURLM_OK;
    const auto record = [&] {
        curl_easy_getinfo(transfer.get(), CURLINFO_RESPONSE_CODE, &outcome.status);
        outcome.bytes = sink.bytes;
        if (!options.range.empty()) {
            char* contentType = nullptr;
            curl_off_t contentLength{-1};
            curl_easy_getinfo(transfer.get(), CURLINFO_CONTENT_TYPE, &contentType);
            curl_easy_getinfo(transfer.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &contentLength);
            if (contentType) outcome.contentType = contentType;
            outcome.contentLength = contentLength;
        }
        if (std::fflush(file.get()) != 0 && !sink.error) sink.error = errno;
    };
    bool checkpointed = false;
    const auto checkpoint = [&] {
        if (checkpointed || !options.checkpointValidator || !sink.bytes || outcome.validator.empty()) return;
        long status{};
        curl_easy_getinfo(transfer.get(), CURLINFO_RESPONSE_CODE, &status);
        if (status == (options.resumeFrom ? 206 : 200)) {
            writeHttpValidator(*options.checkpointValidator, outcome.validator);
            checkpointed = true;
        }
    };
    using Clock = std::chrono::steady_clock;
    auto nextProgress = Clock::now() + std::chrono::seconds(2);
    std::uint64_t reported = options.resumeFrom;
    const auto report = [&] {
        curl_off_t length{-1};
        curl_easy_getinfo(transfer.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
        reported = options.resumeFrom + sink.bytes;
        (*options.progress)(reported, length > 0 ? options.resumeFrom + static_cast<std::uint64_t>(length) : 0);
    };
    if (options.progress) (*options.progress)(reported, 0);
    while (!stop.stop_requested()) {
        polled = curl_multi_perform(client, &pending);
        checkpoint();
        if (polled != CURLM_OK || pending == 0) break;
        if (options.progress && sink.bytes && Clock::now() >= nextProgress) {
            report();
            nextProgress = Clock::now() + std::chrono::seconds(2);
        }
        polled = curl_multi_poll(client, nullptr, 0, 1000, nullptr);
        if (polled != CURLM_OK) break;
    }
    record();
    if (stop.stop_requested()) throw DownloadCanceled{};
    if (sink.spaceError) throw std::system_error(sink.spaceError, "Insufficient disk space for download payload");
    if (sink.error) throw std::system_error(sink.error, std::generic_category(), "Write download file");
    if (polled != CURLM_OK) {
        throw std::runtime_error(std::string("Cannot poll download: ") + curl_multi_strerror(polled));
    }
    int messages{};
    const auto* result = curl_multi_info_read(client, &messages);
    const auto status = result && result->msg == CURLMSG_DONE ? result->data.result : CURLE_RECV_ERROR;
    outcome.rangeRefused = options.resumeFrom > 0 && (outcome.status == 200 || outcome.status == 416 ||
        status == CURLE_RANGE_ERROR || status == CURLE_BAD_DOWNLOAD_RESUME);
    if (status != CURLE_OK) {
        const char* detail = error[0] ? error.data() : curl_easy_strerror(status);
        const auto message = "Cannot download " + url + ": " + detail;
        if (status == CURLE_OPERATION_TIMEDOUT) {
            curl_off_t requested{}, elapsed{};
            curl_easy_getinfo(transfer.get(), CURLINFO_PRETRANSFER_TIME_T, &requested);
            curl_easy_getinfo(transfer.get(), CURLINFO_TOTAL_TIME_T, &elapsed);
            if (requested > 0 && elapsed < curl_off_t{options.timeoutSeconds} * 1'000'000) throw StalledDownload(message);
        }
        if (retryableDownload(status, outcome.status)) throw RetryableDownloadError(message);
        throw std::runtime_error(message);
    }
    if (options.resumeFrom > 0 && outcome.status != 206 && outcome.status != 304) {
        throw std::runtime_error("Server did not continue the partial download: " + url);
    }
    if (std::fclose(file.release()) != 0) throw std::system_error(errno, std::generic_category(), "Close download file");
    if (sink.bytes == 0 && outcome.status != 304) throw std::runtime_error("Download is empty: " + url);
    if (options.progress && reported != options.resumeFrom + sink.bytes) report();
}

void fetchHttps(const std::string& url, const fs::path& destination, std::uint64_t limit, std::stop_token stop,
               long timeoutSeconds, const char* accept) {
    HttpFetchOptions options;
    options.timeoutSeconds = timeoutSeconds;
    options.accept = accept;
    HttpFetchResult result;
    fetchHttps(url, destination, limit, stop, options, result);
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
