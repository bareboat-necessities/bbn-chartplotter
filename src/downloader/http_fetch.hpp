/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <stop_token>
#include <string>

namespace chart {

// HTTP validators of one server version of a file.
struct HttpValidator {
    std::string etag;
    std::string lastModified;

    [[nodiscard]] bool empty() const { return etag.empty() && lastModified.empty(); }
};

using DownloadProgress = std::function<void(std::uint64_t bytes, std::uint64_t totalBytes)>;

class RetryableDownloadError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The server accepted the request, but then sent nothing for lowSpeedSeconds.
class StalledDownload : public RetryableDownloadError {
public:
    using RetryableDownloadError::RetryableDownloadError;
};

class DownloadCanceled : public std::runtime_error {
public:
    DownloadCanceled() : std::runtime_error("Download canceled") {}
};

struct HttpFetchOptions {
    long timeoutSeconds{300};
    // Give up when slower than 512 bytes/s for this long; 0 leaves only the timeout.
    long lowSpeedSeconds{30};
    const char* accept{};
    // Request bounded byte ranges using libcurl's Range syntax. This is independent of resuming a file.
    std::string range;
    // Append to the destination from this offset, if the server still has the version ifRange names.
    std::uint64_t resumeFrom{};
    std::string ifRange;
    // Ask for the body only if it changed since this version.
    HttpValidator unless;
    bool identityEncoding{};
    long receiveBufferBytes{};
    // Use HTTP/1.1, which closes the connection of a stalled transfer. HTTP/2
    // cancels only the request, so the next attempt would stall there too.
    bool closeStalled{};
    const DownloadProgress* progress{};
    // Record the response version while a resumable body is being written.
    const std::filesystem::path* checkpointValidator{};
    // Check the remaining transfer limit against available disk space just
    // before the first body write. A bodyless 304 needs no download space.
    bool checkPayloadSpace{};
    // Optional streaming digest input. Only newly written response bytes are reported.
    std::function<void(const char*, std::size_t)> onWrite{};
};

struct HttpFetchResult {
    long status{};
    HttpValidator validator;
    std::uint64_t bytes{};
    std::string contentType;
    std::string contentRange;
    std::int64_t contentLength{-1};
    // The response ignored or rejected the requested byte range.
    bool rangeRefused{};
};

// Retain connections across sequential transfers in an owning worker scope.
// On Windows the multi handle must be destroyed before the thread enters DLL
// detach, rather than by a nontrivial thread_local destructor. A nested scope
// has its own cache; callers must create and destroy it on the same thread.
class HttpFetchSession {
public:
    HttpFetchSession() noexcept;
    ~HttpFetchSession();
    HttpFetchSession(const HttpFetchSession&) = delete;
    HttpFetchSession& operator=(const HttpFetchSession&) = delete;

private:
    void* handle_{};
    HttpFetchSession* previous_{};

    friend void fetchHttps(const std::string&, const std::filesystem::path&, std::uint64_t,
                           std::stop_token, const HttpFetchOptions&, HttpFetchResult&);
};

// Fetch an HTTPS URL into destination, or append to it from options.resumeFrom.
// A stop request interrupts a stalled transfer. outcome is filled in as the
// response arrives, so callers can inspect it when the fetch throws.
void fetchHttps(const std::string& url, const std::filesystem::path& destination, std::uint64_t limit,
                std::stop_token stop, const HttpFetchOptions& options, HttpFetchResult& outcome);
void fetchHttps(const std::string& url, const std::filesystem::path& destination, std::uint64_t limit,
                std::stop_token stop, long timeoutSeconds = 300, const char* accept = nullptr);

// The validators of a downloaded file are kept beside it, in <file>.validator.
std::filesystem::path httpValidatorFile(const std::filesystem::path& file);
HttpValidator readHttpValidator(const std::filesystem::path& file);
void writeHttpValidator(const std::filesystem::path& file, const HttpValidator& validator);

} // namespace chart
