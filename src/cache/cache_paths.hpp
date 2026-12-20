/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace chart {

// Cache records keep paths as UTF-8 text with '/' separators on every
// platform, so a cache written on Windows reads the same on Linux.
[[nodiscard]] inline std::string portablePathText(const std::filesystem::path& path) {
    const auto text = path.generic_u8string();
    return {text.begin(), text.end()};
}

[[nodiscard]] inline std::filesystem::path pathFromPortableText(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// Whether stored text names an absolute path on any supported platform.
// A drive letter counts on Linux too, so a record written on Windows is
// never joined to a Linux cache directory, and vice versa.
[[nodiscard]] inline bool absolutePathText(std::string_view text) {
    if (text.empty()) return false;
    if (text.front() == '/' || text.front() == '\\') return true;
    const auto drive = text.front();
    return text.size() >= 2 && text[1] == ':' && ((drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z'));
}

// The part of `path` below `directory`, or an empty path when it lies
// elsewhere. Both are compared lexically.
[[nodiscard]] inline std::filesystem::path pathWithin(const std::filesystem::path& path,
                                                      const std::filesystem::path& directory) {
    if (path.empty() || directory.empty()) return {};
    auto base = directory.lexically_normal();
    if (!base.has_filename() && base.has_relative_path()) base = base.parent_path(); // "/cache/" -> "/cache"
    auto relative = path.lexically_normal().lexically_relative(base);
    if (relative.empty() || relative == "." || *relative.begin() == "..") return {};
    return relative;
}

// The text that a cache record stores for `path`. A file inside the cache
// is stored relative to the cache directory, so a cache can be moved, copied
// to another machine or unpacked on another operating system. A path
// elsewhere, such as a local chart folder, stays absolute. Text without a
// root is already a record and is returned unchanged.
[[nodiscard]] inline std::string cacheRecordPath(const std::filesystem::path& cacheDirectory,
                                                 const std::filesystem::path& path) {
    if (path.empty() || !path.has_root_path()) return portablePathText(path);
    std::error_code error;
    auto root = cacheDirectory.empty() ? std::filesystem::path{} : std::filesystem::absolute(cacheDirectory, error);
    if (error) root.clear();
    if (auto relative = pathWithin(path, root); !relative.empty()) return portablePathText(relative);
    if (!root.empty()) {
        // Sources are usually named through the canonical cache directory.
        const auto canonical = std::filesystem::weakly_canonical(root, error);
        if (!error && canonical != root) {
            if (auto relative = pathWithin(path, canonical); !relative.empty()) return portablePathText(relative);
        }
    }
    return portablePathText(path);
}

// The inverse of cacheRecordPath. `cacheDirectory` should be the canonical
// cache directory, which reproduces the paths that the cache itself builds.
[[nodiscard]] inline std::filesystem::path resolveCacheRecordPath(const std::filesystem::path& cacheDirectory,
                                                                  std::string_view stored) {
    if (stored.empty()) return {};
    auto path = pathFromPortableText(stored);
    if (absolutePathText(stored) || cacheDirectory.empty()) return path;
    return cacheDirectory / path.make_preferred();
}

} // namespace chart
