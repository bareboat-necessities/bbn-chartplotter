#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <span>
#include <string_view>
#include <vector>

namespace chart {

// Reads a whole regular file of at most maxBytes into memory with one read
// call where the kernel allows it. Throws std::runtime_error otherwise.
std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path, std::size_t maxBytes);

// A new file beside its destination. publish() renames it into place, so
// readers see either the previous file or the complete new one. The file is
// removed if it is never published. Cache files are not synced: each format
// carries a checksum, and a damaged file is rebuilt.
class StagedFile {
public:
    explicit StagedFile(const std::filesystem::path& destination);
    ~StagedFile();
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
    void publish();

private:
    std::filesystem::path destination_;
    std::filesystem::path path_;
    bool published_{};
};

// Writes the parts in order to a staged file, then publishes it.
void publishFile(const std::filesystem::path& destination,
                 std::initializer_list<std::span<const std::uint8_t>> parts);

// Names the prefix of staged files, so cache pruning can recognise leftovers.
inline constexpr std::string_view stagedFilePrefix = ".chart-cache-";

// Cache pruning removes entries that have not been used for a while. Reads
// refresh an entry's modification time at most once a day, so a cache in
// daily use costs one metadata update per entry per day.
void markCacheEntryUsed(const std::filesystem::path& path);

} // namespace chart
