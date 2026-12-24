/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <ios>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace chart {

struct CacheReadStreamCloser {
    void operator()(std::FILE* stream) const noexcept { std::fclose(stream); }
};

using CacheReadStream = std::unique_ptr<std::FILE, CacheReadStreamCloser>;

// Open a regular cache file for seekable reads without waiting for a pipe.
CacheReadStream openCacheReadStream(const std::filesystem::path& path);

// Throws std::runtime_error unless path is a regular file of at most maxBytes.
std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path, std::size_t maxBytes);

// A temporary file beside destination. publish() renames it into place;
// otherwise it is removed.
class StagedFile {
public:
    explicit StagedFile(const std::filesystem::path& destination);
    ~StagedFile();
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
    // Opens the empty file for a stream without truncating it again. ext4
    // starts writing a truncated file to the disk when it is closed, so
    // scratch data would reach an SD card even if removed immediately.
    static constexpr std::ios::openmode streamMode = std::ios::in | std::ios::out | std::ios::binary;
    void publish();

private:
    std::filesystem::path destination_;
    std::filesystem::path path_;
    bool published_{};
};

// With syncBeforeRename, flush staged data before replacing an existing name.
// The caller still flushes the directory before publishing durable references.
void publishFile(const std::filesystem::path& destination,
                 std::initializer_list<std::span<const std::uint8_t>> parts, bool syncBeforeRename = false);

inline constexpr std::string_view stagedFilePrefix = ".chart-cache-";

// Refreshes the modification time used by pruning, at most once a day.
void markCacheEntryUsed(const std::filesystem::path& path);

} // namespace chart
