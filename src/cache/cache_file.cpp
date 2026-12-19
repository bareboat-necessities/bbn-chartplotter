/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "cache/preparation_profile.hpp"
#include "cache_file.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;

class Descriptor {
public:
    explicit Descriptor(int descriptor) : descriptor_(descriptor) {}
    ~Descriptor() {
        if (descriptor_ >= 0) chart::platform::close(descriptor_);
    }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    [[nodiscard]] int get() const { return descriptor_; }
    int release() { return std::exchange(descriptor_, -1); }

private:
    int descriptor_;
};

int openRegularCacheFile(const fs::path& path, chart::platform::FileInfo& info) {
    Descriptor opened(chart::platform::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (opened.get() < 0 || chart::platform::fstat(opened.get(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) {
        throw std::runtime_error("Cannot read cache file: " + path.string());
    }
    return opened.release();
}

void writeAll(int descriptor, std::span<const std::uint8_t> bytes, const fs::path& path) {
    while (!bytes.empty()) {
        const auto count = chart::platform::write(descriptor, bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::system_error(errno, std::generic_category(), "Write " + path.string());
        bytes = bytes.subspan(static_cast<std::size_t>(count));
    }
}

} // namespace

CacheReadStream openCacheReadStream(const fs::path& path) {
    chart::platform::FileInfo info {};
    Descriptor file(openRegularCacheFile(path, info));
    auto* stream = ::fdopen(file.get(), "rb");
    if (!stream) throw std::system_error(errno, std::generic_category(), "Open " + path.string());
    file.release();
    return CacheReadStream(stream);
}

std::vector<std::uint8_t> readWholeFile(const fs::path& path, std::size_t maxBytes) {
    chart::platform::FileInfo info {};
    const Descriptor file(openRegularCacheFile(path, info));
    if (static_cast<std::uint64_t>(info.st_size) > maxBytes) {
        throw std::runtime_error("Invalid cache file size: " + path.string());
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(info.st_size));
    for (std::size_t done = 0; done < bytes.size();) {
        const auto count = chart::platform::read(file.get(), bytes.data() + done, bytes.size() - done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::runtime_error("Truncated cache file: " + path.string());
        done += static_cast<std::size_t>(count);
    }
    return bytes;
}

StagedFile::StagedFile(const fs::path& destination) : destination_(destination) {
    auto parent = destination.parent_path();
    if (parent.empty()) parent = ".";
    fs::create_directories(parent);
    auto pattern = (parent / (std::string(stagedFilePrefix) + "XXXXXX")).string();
    const Descriptor file(chart::platform::mkostemp(pattern.data(), O_CLOEXEC));
    if (file.get() < 0) throw std::system_error(errno, std::generic_category(), "Create staged cache file");
    // Keep the permissions of a file created by an ordinary stream.
#ifndef _WIN32
    ::fchmod(file.get(), 0644);
#endif
    path_ = std::move(pattern);
}

StagedFile::~StagedFile() {
    if (!published_) {
        std::error_code ignored;
        fs::remove(path_, ignored);
    }
}

void StagedFile::publish() {
    prep::Timer timer(prep::publish);
    chart::platform::publish(path_, destination_);
    published_ = true;
}

void publishFile(const fs::path& destination, std::initializer_list<std::span<const std::uint8_t>> parts,
                 bool syncBeforeRename) {
    StagedFile staged(destination);
    {
        const Descriptor file(chart::platform::open(staged.path(), O_WRONLY | O_TRUNC | O_CLOEXEC));
        if (file.get() < 0) throw std::system_error(errno, std::generic_category(), "Open " + staged.path().string());
        for (const auto part : parts) writeAll(file.get(), part, staged.path());
        prep::Timer timer(prep::fileSync, syncBeforeRename);
        while (syncBeforeRename && chart::platform::fsync(file.get()) != 0) {
            if (errno != EINTR) {
                throw std::system_error(errno, std::generic_category(), "Sync " + staged.path().string());
            }
        }
    }
    staged.publish();
}

void markCacheEntryUsed(const fs::path& path) {
    chart::platform::FileInfo info {};
    if (chart::platform::stat(path, &info) != 0) return;
    const auto modified = std::chrono::seconds(info.st_mtim.tv_sec);
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    if (now - modified < std::chrono::hours(24)) return;
    chart::platform::touch(path);
}

} // namespace chart
