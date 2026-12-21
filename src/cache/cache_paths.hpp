/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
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
// elsewhere, such as a local chart folder, stays absolute, and so does a
// name that would read as an absolute path, such as "C:harbor.000". Text
// without a root is already a record and is returned unchanged.
[[nodiscard]] inline std::string cacheRecordPath(const std::filesystem::path& cacheDirectory,
                                                 const std::filesystem::path& path) {
    if (path.empty() || !path.has_root_path()) return portablePathText(path);
    const auto relative = [&](const std::filesystem::path& file, const std::filesystem::path& directory) {
        const auto inside = pathWithin(file, directory);
        if (inside.empty()) return std::string{};
        auto text = portablePathText(inside);
        return absolutePathText(text) ? std::string{} : text;
    };
    // After a link, ".." names the parent of the link's target, which a
    // lexical comparison cannot see. Compare such paths once resolved.
    const auto parentReference = [](const std::filesystem::path& name) {
        return std::ranges::any_of(name, [](const std::filesystem::path& part) { return part == ".."; });
    };
    std::error_code error;
    auto root = cacheDirectory.empty() ? std::filesystem::path{} : std::filesystem::absolute(cacheDirectory, error);
    if (error || root.empty()) return portablePathText(path);
    const bool lexical = !parentReference(path);
    if (lexical && !parentReference(root)) {
        if (auto text = relative(path, root); !text.empty()) return text;
    }
    // Sources are usually named through the canonical cache directory, but
    // may also pass through another link to it.
    const auto canonical = std::filesystem::weakly_canonical(root, error);
    if (error) return portablePathText(path);
    if (lexical && canonical != root) {
        if (auto text = relative(path, canonical); !text.empty()) return text;
    }
    const auto resolved = std::filesystem::weakly_canonical(path, error);
    if (!error && resolved != path) {
        if (auto text = relative(resolved, canonical); !text.empty()) return text;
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
