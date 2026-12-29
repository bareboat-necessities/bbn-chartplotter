/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <fcntl.h>
#include <sys/stat.h>

#ifndef _WIN32
#include <sys/file.h>
#include <sys/uio.h>
#include <unistd.h>
#else
// Extra flags used by the file layer, outside the UCRT open flag range.
#ifndef O_ACCMODE
#define O_ACCMODE (O_RDONLY | O_WRONLY | O_RDWR)
#endif
#define O_CLOEXEC 0x100000
#define O_NOFOLLOW 0x200000
#define O_NONBLOCK 0x400000
#define O_DIRECTORY 0x800000
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#endif
#endif

namespace chart::platform {
namespace fs = std::filesystem;

#ifdef _WIN32
using Offset = std::int64_t;
using Device = std::uint64_t;
using Inode = std::uint64_t;
struct FileInfo {
    Device st_dev{};
    Inode st_ino{};
    Offset st_size{};
    unsigned st_mode{}, st_nlink{};
    timespec st_mtim{}, st_ctim{}, st_atim{};
};
struct IoVec { void* iov_base; std::size_t iov_len; };

int open(const fs::path& path, int flags, int mode = 0);
int stat(const fs::path& path, FileInfo* info);
int lstat(const fs::path& path, FileInfo* info);
int fstat(int fd, FileInfo* info);
int flock(int fd, int mode);
int fsync(int fd);
int unlink(const fs::path& path);
int close(int fd);
std::ptrdiff_t read(int fd, void* data, std::size_t bytes);
std::ptrdiff_t write(int fd, const void* data, std::size_t bytes);
std::ptrdiff_t pread(int fd, void* data, std::size_t bytes, Offset offset);
std::ptrdiff_t writev(int fd, const IoVec* parts, int count);
std::ptrdiff_t preadv(int fd, const IoVec* parts, int count, Offset offset);
int fseeko(std::FILE* file, Offset offset, int origin);
int mkostemp(char* pattern, int flags);
inline int mkstemp(char* pattern) { return mkostemp(pattern, O_CLOEXEC); }
char* mkdtemp(char* pattern);
int getpid();
void touch(const fs::path& path);
void publish(const fs::path& from, const fs::path& to);
#else
using Offset = off_t;
using Device = dev_t;
using Inode = ino_t;
using FileInfo = struct stat;
using IoVec = struct iovec;
inline int open(const fs::path& path, int flags, int mode = 0) { return ::open(path.c_str(), flags, mode); }
inline int stat(const fs::path& path, FileInfo* info) { return ::stat(path.c_str(), info); }
inline int lstat(const fs::path& path, FileInfo* info) { return ::lstat(path.c_str(), info); }
using ::fstat;
using ::flock;
using ::fsync;
inline int unlink(const fs::path& path) { return ::unlink(path.c_str()); }
using ::close;
using ::read;
using ::write;
using ::pread;
using ::writev;
using ::preadv;
using ::fseeko;
using ::mkostemp;
using ::mkstemp;
using ::mkdtemp;
using ::getpid;
inline void touch(const fs::path& path) { ::utimensat(AT_FDCWD, path.c_str(), nullptr, 0); }
inline void publish(const fs::path& from, const fs::path& to) { fs::rename(from, to); }
#endif

// GDAL and SQLite accept UTF-8 filenames, while Windows paths are UTF-16.
inline std::string utf8(const fs::path& path) {
#ifdef _WIN32
    const auto value = path.u8string();
    return {value.begin(), value.end()};
#else
    return path.native();
#endif
}
// Keep existing narrow strings (including GDAL virtual paths) unchanged.
inline const std::string& narrow(const std::string& text) { return text; }
#ifdef _WIN32
inline std::string narrow(const fs::path& path) {
    auto value = utf8(path);
    // GDAL virtual filesystems use '/' for archive member names even on
    // Windows, where filesystem::path appends components using '\'.
    if (value.starts_with("/vsi") || value.starts_with("\\vsi")) {
        for (auto& ch : value) if (ch == '\\') ch = '/';
    }
    return value;
}
#else
inline const std::string& narrow(const fs::path& path) { return path.native(); }
#endif
inline const std::string narrow(const char* text) { return text; }
// Write a complete sibling file, then atomically claim the destination.
std::error_code writeNewFile(const fs::path& path, std::string_view contents);
std::FILE* openStream(const fs::path& path, const char* mode);
// Hints for long sequential files. They return without waiting for the device
// and have no effect outside Linux.
void startWriteback(int fd, std::uint64_t offset, std::uint64_t size);
void dropCache(int fd, std::uint64_t offset, std::uint64_t size);
void readAhead(int fd, std::uint64_t offset, std::uint64_t size);
// Waits for the writes that startWriteback began. It makes nothing durable and
// does not report errors, which remain for sync(). No effect outside Linux.
void awaitWriteback(int fd, std::uint64_t offset, std::uint64_t size);
// On Linux, sync() waits until all writes to the filesystem that holds this
// directory are durable. One call replaces a flush per file. Construct it
// before the first write: another process can otherwise be the only one that
// learns of an earlier write error.
class FilesystemSync {
    int file_{-1};

public:
    explicit FilesystemSync(const fs::path& directory);
    ~FilesystemSync();
    FilesystemSync(const FilesystemSync&) = delete;
    FilesystemSync& operator=(const FilesystemSync&) = delete;
    void sync();
};
// Make created and renamed entries of one directory durable.
void syncDirectory(const fs::path& directory);
void initializeRuntime();
void lowerThreadPriority();
// Whether a person can read a question and type the answer.
bool interactiveConsole();
std::uint64_t physicalMemory();
fs::path executablePath();
// A data file installed beside the executable, else the first existing fallback.
fs::path packagedFile(std::string_view name, std::initializer_list<fs::path> fallbacks);
std::string processStamp(std::string_view pid);
} // namespace chart::platform
