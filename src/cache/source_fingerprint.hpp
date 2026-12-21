/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

[[nodiscard]] inline constexpr bool isCacheDigest(std::string_view text) {
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

// The digest covers each file's name, size and content, never its location,
// so it is the same on every installation. With a cache directory, digests
// are remembered by file identity (device, inode, size, modification and
// change times), so unchanged files are not read again. Files inside the
// cache are also remembered by their place in it, size and modification
// time, which a copy or archive of the cache that keeps timestamps
// reproduces on another machine or operating system.
std::string fingerprintSources(const std::vector<std::filesystem::path>& paths,
                               std::stop_token stop, std::string_view context = {},
                               const std::filesystem::path& cacheDirectory = {});

// A successful publication may change ctime. Reuse the known digest only
// when the filename component that participates in the hash is unchanged.
void rememberRenamedSource(const std::filesystem::path& from, const std::filesystem::path& to,
                           const std::string& digest, const std::filesystem::path& cacheDirectory);

} // namespace chart
