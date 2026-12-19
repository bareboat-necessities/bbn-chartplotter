/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "platform/files.hpp"
#include "cache/preparation_profile.hpp"
#include <sys/stat.h>
#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <thread>

namespace chart {

// Retaken if pruning unlinked the lock file meanwhile.
class CacheLock {
public:
    explicit CacheLock(const std::filesystem::path& file, std::stop_token stop, int operation = LOCK_EX) {
        prep::Timer timer(prep::lock);
        for (;;) {
            if (stop.stop_requested()) throw std::runtime_error("Chart cache lock canceled");
            descriptor_ = chart::platform::open(file, O_RDONLY | O_CREAT | O_CLOEXEC | O_NONBLOCK, 0600);
            // A cold cache (or concurrent pruning) may not have the parent yet.
            // Avoid another filesystem lookup for the common, existing-lock case.
            if (descriptor_ < 0 && errno == ENOENT && file.has_parent_path()) {
                std::filesystem::create_directories(file.parent_path());
                descriptor_ = chart::platform::open(file, O_RDONLY | O_CREAT | O_CLOEXEC | O_NONBLOCK, 0600);
            }
            if (descriptor_ < 0) {
                throw std::system_error(errno, std::generic_category(), "Open chart cache lock " + file.string());
            }
            try {
                chart::platform::FileInfo held {};
                if (chart::platform::fstat(descriptor_, &held) != 0) {
                    throw std::system_error(errno, std::generic_category(), "Inspect chart cache lock");
                }
                if (!S_ISREG(held.st_mode)) {
                    throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                            "Chart cache lock is not a regular file");
                }
                const int mode = operation | (stop.stop_possible() ? LOCK_NB : 0);
                // Retry quickly at first: most holders finish a cache read within a few milliseconds.
                auto delay = std::chrono::microseconds(500);
                while (chart::platform::flock(descriptor_, mode) != 0) {
                    const int error = errno;
                    if (stop.stop_requested()) throw std::runtime_error("Chart cache lock canceled");
                    if (error == EWOULDBLOCK && (operation & LOCK_NB) == 0) {
                        std::this_thread::sleep_for(delay);
                        delay = std::min<std::chrono::microseconds>(delay * 2, std::chrono::milliseconds(20));
                    } else if (error != EINTR) {
                        throw std::system_error(error, std::generic_category(), "Lock chart cache");
                    }
                }
                chart::platform::FileInfo current {};
                if (chart::platform::stat(file, &current) == 0 &&
                    held.st_dev == current.st_dev && held.st_ino == current.st_ino) {
                    return;
                }
            } catch (...) {
                chart::platform::close(descriptor_);
                throw;
            }
            chart::platform::close(descriptor_);
        }
    }
    ~CacheLock() { chart::platform::close(descriptor_); }
    CacheLock(const CacheLock&) = delete;
    CacheLock& operator=(const CacheLock&) = delete;

private:
    int descriptor_{-1};
};

} // namespace chart
