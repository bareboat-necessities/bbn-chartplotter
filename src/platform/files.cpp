/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "platform/files.hpp"
#include "platform/long_path.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <random>
#include <sstream>
#include <system_error>
#include <charconv>
#include <climits>

#ifdef _WIN32
#include <optional>
#include <windows.h>
#include <io.h>
#include <process.h>

namespace chart::platform {
namespace {

int failure(DWORD code = GetLastError()) {
    switch (code) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: errno = ENOENT; break;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: errno = EEXIST; break;
    case ERROR_LOCK_VIOLATION: case ERROR_SHARING_VIOLATION: errno = EWOULDBLOCK; break;
    case ERROR_ACCESS_DENIED: errno = EACCES; break;
    case ERROR_INVALID_HANDLE: errno = EBADF; break;
    case ERROR_INVALID_NAME: errno = EINVAL; break;
    case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
    case ERROR_DISK_FULL: errno = ENOSPC; break;
    default: errno = EIO; break;
    }
    return -1;
}

HANDLE handle(int fd) { return reinterpret_cast<HANDLE>(::_get_osfhandle(fd)); }

timespec timestamp(LARGE_INTEGER time) {
    constexpr std::int64_t epoch = 116444736000000000LL;
    const auto ticks = time.QuadPart - epoch;
    const auto seconds = ticks / 10000000;
    auto remainder = ticks % 10000000;
    if (remainder < 0) remainder += 10000000;
    return {static_cast<time_t>(seconds - (ticks % 10000000 < 0)), static_cast<long>(remainder * 100)};
}

int inspect(HANDLE file, FileInfo* info) {
    BY_HANDLE_FILE_INFORMATION identity{};
    FILE_BASIC_INFO times{};
    if (!GetFileInformationByHandle(file, &identity) ||
        !GetFileInformationByHandleEx(file, FileBasicInfo, &times, sizeof(times))) return failure();
    info->st_dev = identity.dwVolumeSerialNumber;
    info->st_ino = (static_cast<std::uint64_t>(identity.nFileIndexHigh) << 32) | identity.nFileIndexLow;
    info->st_size = static_cast<Offset>((static_cast<std::uint64_t>(identity.nFileSizeHigh) << 32) |
                                         identity.nFileSizeLow);
    info->st_nlink = identity.nNumberOfLinks;
    info->st_mode = identity.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? 0 :
        identity.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? _S_IFDIR : _S_IFREG;
    info->st_mtim = timestamp(times.LastWriteTime);
    info->st_ctim = timestamp(times.ChangeTime);
    info->st_atim = timestamp(times.LastAccessTime);
    return 0;
}

// Reads the metadata of a path without opening it, in a third of the time.
// Windows 11 24H2 added the call. Older SDKs declare neither it nor its result.
struct NamedFileInfo {
    LARGE_INTEGER fileId, creationTime, lastAccessTime, lastWriteTime, changeTime, allocationSize, endOfFile;
    ULONG fileAttributes, reparseTag, numberOfLinks, deviceType, deviceCharacteristics, reserved;
    LARGE_INTEGER volumeSerialNumber;
    BYTE fileId128[16];
};
static_assert(sizeof(NamedFileInfo) == 104);

std::optional<int> inspectName(const fs::path& path, FileInfo* info) {
    using Query = BOOL(WINAPI*)(PCWSTR, int, PVOID, ULONG);
    static const auto query = [] {
        const auto library = LoadLibraryExW(L"api-ms-win-core-file-l2-1-4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return library ? reinterpret_cast<Query>(GetProcAddress(library, "GetFileInformationByName")) : nullptr;
    }();
    constexpr int basicInfoByName = 3; // FileStatBasicByNameInfo
    constexpr ULONG remoteDevice = 0x10; // FILE_REMOTE_DEVICE
    NamedFileInfo named{};
    // Callers compare this identity with fstat(). Open the file instead where
    // the two can differ: through links and on network shares.
    if (!query) return std::nullopt;
    if (!query(path.c_str(), basicInfoByName, &named, sizeof(named))) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return failure(error);
        return std::nullopt;
    }
    if (named.fileAttributes & FILE_ATTRIBUTE_REPARSE_POINT || named.deviceCharacteristics & remoteDevice ||
        !named.fileId.QuadPart || !named.volumeSerialNumber.LowPart) return std::nullopt;
    info->st_dev = named.volumeSerialNumber.LowPart;
    info->st_ino = static_cast<std::uint64_t>(named.fileId.QuadPart);
    info->st_size = named.endOfFile.QuadPart;
    info->st_nlink = named.numberOfLinks;
    info->st_mode = named.fileAttributes & FILE_ATTRIBUTE_DIRECTORY ? _S_IFDIR : _S_IFREG;
    info->st_mtim = timestamp(named.lastWriteTime);
    info->st_ctim = timestamp(named.changeTime);
    info->st_atim = timestamp(named.lastAccessTime);
    return 0;
}

int inspectPath(const fs::path& path, FileInfo* info, bool follow) {
    if (const auto result = inspectName(path, info)) return *result;
    const auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), nullptr);
    if (file == INVALID_HANDLE_VALUE) return failure();
    const auto result = inspect(file, info);
    CloseHandle(file);
    return result;
}

constexpr auto sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

void randomSuffix(char* suffix) {
    constexpr std::string_view alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    thread_local std::random_device random;
    for (int i = 0; i < 6; ++i) suffix[i] = alphabet[random() % alphabet.size()];
}

} // namespace

fs::path extendedPath(fs::path path) {
    path.make_preferred();
    if (path.native().starts_with(LR"(\\?\)") || path.native().starts_with(LR"(\\.\)")) return path;
    // Resolve relative components before switching to verbatim syntax.
    std::array<wchar_t, 32768> full;
    const auto size = GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    if (!size || size >= full.size())
        throw fs::filesystem_error("Resolve path", path,
            std::error_code(size ? ERROR_FILENAME_EXCED_RANGE : GetLastError(), std::system_category()));
    const std::wstring_view name(full.data(), size);
    if (name.starts_with(LR"(\\)")) return LR"(\\?\UNC\)" + std::wstring(name.substr(2));
    return LR"(\\?\)" + std::wstring(name);
}

int open(const fs::path& path, int flags, int) {
    const bool writable = (flags & O_ACCMODE) != O_RDONLY;
    const DWORD access = (flags & O_ACCMODE) == O_WRONLY ? GENERIC_WRITE :
        writable ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    const DWORD creation = flags & O_CREAT
        ? (flags & O_EXCL ? CREATE_NEW : flags & O_TRUNC ? CREATE_ALWAYS : OPEN_ALWAYS)
        : (flags & O_TRUNC ? TRUNCATE_EXISTING : OPEN_EXISTING);
    const auto file = CreateFileW(path.c_str(), access, sharing, nullptr, creation,
        FILE_FLAG_BACKUP_SEMANTICS | (flags & O_NOFOLLOW ? FILE_FLAG_OPEN_REPARSE_POINT : 0), nullptr);
    if (file == INVALID_HANDLE_VALUE) return failure();
    // Most callers inspect the descriptor themselves. Three more queries here
    // would add two fifths to the cost of opening a cache file.
    if (flags & (O_NOFOLLOW | O_DIRECTORY)) {
        FileInfo info{};
        if (inspect(file, &info) != 0 || (flags & O_NOFOLLOW && info.st_mode == 0) ||
            (flags & O_DIRECTORY && !S_ISDIR(info.st_mode))) {
            CloseHandle(file);
            errno = EINVAL;
            return -1;
        }
    }
    // The CRT owns this handle from now on. All cache payloads are binary.
    const auto fd = ::_open_osfhandle(reinterpret_cast<intptr_t>(file),
        (flags & O_ACCMODE) | _O_BINARY | _O_NOINHERIT);
    if (fd < 0) CloseHandle(file);
    return fd;
}

int stat(const fs::path& path, FileInfo* info) { return inspectPath(path, info, true); }
int lstat(const fs::path& path, FileInfo* info) { return inspectPath(path, info, false); }
int fstat(int fd, FileInfo* info) { return inspect(handle(fd), info); }

int flock(int fd, int mode) {
    // Reserve one byte beyond the payload range. Shared and exclusive locks
    // coordinate separate processes as well as threads with separate handles.
    OVERLAPPED position{};
    position.OffsetHigh = 0x7fffffff;
    position.Offset = 0xfffffffe;
    const DWORD flags = (mode & LOCK_EX ? LOCKFILE_EXCLUSIVE_LOCK : 0) |
                        (mode & LOCK_NB ? LOCKFILE_FAIL_IMMEDIATELY : 0);
    return LockFileEx(handle(fd), flags, 0, 1, 0, &position) ? 0 : failure();
}

int fsync(int fd) {
    FileInfo info{};
    if (fstat(fd, &info) != 0) return -1;
    // Windows supports flushing file contents and write-through renames.
    // There is no portable directory fsync equivalent on NTFS.
    if (S_ISDIR(info.st_mode)) return 0;
    if (FlushFileBuffers(handle(fd))) return 0;
    if (GetLastError() != ERROR_ACCESS_DENIED) return failure();
    const auto file = ReOpenFile(handle(fd), GENERIC_WRITE, sharing, 0);
    if (file == INVALID_HANDLE_VALUE) return failure();
    const auto result = FlushFileBuffers(file) ? 0 : failure();
    CloseHandle(file);
    return result;
}

int close(int fd) { return ::_close(fd); }
int unlink(const fs::path& path) { return ::_wunlink(path.c_str()); }
std::ptrdiff_t read(int fd, void* data, std::size_t bytes) {
    return ::_read(fd, data, static_cast<unsigned>(std::min<std::size_t>(bytes, INT_MAX)));
}
std::ptrdiff_t write(int fd, const void* data, std::size_t bytes) {
    return ::_write(fd, data, static_cast<unsigned>(std::min<std::size_t>(bytes, INT_MAX)));
}
std::ptrdiff_t pread(int fd, void* data, std::size_t bytes, Offset offset) {
    // A synchronous Win32 handle has a shared file pointer. Preserve it for
    // the stdio reader and serialize positional reads of the same descriptor.
    // Reads of other files proceed in parallel.
    static std::array<std::mutex, 64> mutexes;
    const std::lock_guard lock(mutexes[static_cast<unsigned>(fd) % mutexes.size()]);
    const auto before = ::_lseeki64(fd, 0, SEEK_CUR);
    if (before < 0 || ::_lseeki64(fd, offset, SEEK_SET) < 0) return -1;
    const auto result = platform::read(fd, data, bytes);
    const auto saved = errno;
    if (::_lseeki64(fd, before, SEEK_SET) < 0) return -1;
    errno = saved;
    return result;
}

std::ptrdiff_t writev(int fd, const IoVec* parts, int count) {
    std::ptrdiff_t total{};
    for (int i = 0; i < count; ++i) {
        if (!parts[i].iov_len) continue;
        const auto done = platform::write(fd, parts[i].iov_base, parts[i].iov_len);
        if (done < 0) return total ? total : done;
        total += done;
        if (static_cast<std::size_t>(done) != parts[i].iov_len) break;
    }
    return total;
}
std::ptrdiff_t preadv(int fd, const IoVec* parts, int count, Offset offset) {
    std::ptrdiff_t total{};
    for (int i = 0; i < count; ++i) {
        if (!parts[i].iov_len) continue;
        const auto done = platform::pread(fd, parts[i].iov_base, parts[i].iov_len, offset + total);
        if (done < 0) return total ? total : done;
        total += done;
        if (static_cast<std::size_t>(done) != parts[i].iov_len) break;
    }
    return total;
}
int fseeko(std::FILE* file, Offset offset, int origin) { return ::_fseeki64(file, offset, origin); }

int mkostemp(char* pattern, int flags) {
    const auto length = std::strlen(pattern);
    if (length < 6 || std::string_view(pattern + length - 6) != "XXXXXX") { errno = EINVAL; return -1; }
    for (int attempt = 0; attempt < 128; ++attempt) {
        randomSuffix(pattern + length - 6);
        const auto fd = platform::open(fs::path(pattern), O_RDWR | O_CREAT | O_EXCL | flags);
        if (fd >= 0 || errno != EEXIST) return fd;
    }
    errno = EEXIST;
    return -1;
}
char* mkdtemp(char* pattern) {
    const auto length = std::strlen(pattern);
    if (length < 6 || std::string_view(pattern + length - 6) != "XXXXXX") { errno = EINVAL; return nullptr; }
    for (int attempt = 0; attempt < 128; ++attempt) {
        randomSuffix(pattern + length - 6);
        if (CreateDirectoryW(fs::path(pattern).c_str(), nullptr)) return pattern;
        failure();
        if (errno != EEXIST) return nullptr;
    }
    errno = EEXIST;
    return nullptr;
}
int getpid() { return ::_getpid(); }
void touch(const fs::path& path) {
    const auto file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, sharing, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    SetFileTime(file, nullptr, &now, &now);
    CloseHandle(file);
}
void publish(const fs::path& from, const fs::path& to) {
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw fs::filesystem_error("Publish cache file", from, to, std::error_code(GetLastError(), std::system_category()));
}
std::FILE* openStream(const fs::path& path, const char* mode) {
    const std::wstring wideMode(mode, mode + std::strlen(mode));
    return ::_wfopen(path.c_str(), wideMode.c_str());
}
void startWriteback(int, std::uint64_t, std::uint64_t) {}
void dropCache(int, std::uint64_t, std::uint64_t) {}
void readAhead(int, std::uint64_t, std::uint64_t) {}
void awaitWriteback(int, std::uint64_t, std::uint64_t) {}
FilesystemSync::FilesystemSync(const fs::path&) {}
FilesystemSync::~FilesystemSync() = default;
void FilesystemSync::sync() {}
void lowerThreadPriority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
bool interactiveConsole() { return ::_isatty(::_fileno(stdin)) && ::_isatty(::_fileno(stdout)); }
void initializeRuntime() {
    // libcurl uses Schannel, which verifies servers against the Windows
    // certificate store. The package carries no CA bundle.
    const auto root = executablePath().parent_path().parent_path();
    const auto supply = [&](const wchar_t* name, const fs::path& relative, bool replace = false) {
        if (!replace && ::_wgetenv(name)) return;
        const auto value = root / relative;
        if (fs::exists(value)) ::_wputenv_s(name, value.c_str());
    };
    // The package ships its own GDAL, whose tables must come from the same version.
    supply(L"GDAL_DATA", "share/chart_api/gdal", true);
    supply(L"GDAL_DATA", "share/bbn-chartplotter/gdal", true);
    supply(L"PROJ_DATA", "share/proj");
    supply(L"FONTCONFIG_FILE", "etc/fonts/fonts.conf");
}
std::uint64_t physicalMemory() {
    MEMORYSTATUSEX info{};
    info.dwLength = sizeof(info);
    return GlobalMemoryStatusEx(&info) ? info.ullTotalPhys : 0;
}
fs::path executablePath() {
    std::wstring name(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!count || count >= name.size()) return {};
    name.resize(count);
    return fs::path(name);
}
std::string processStamp(std::string_view pid) {
    DWORD number{};
    const auto parsed = std::from_chars(pid.data(), pid.data() + pid.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != pid.data() + pid.size()) return {};
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, number);
    if (!process) return {};
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool live = WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
                      GetProcessTimes(process, &created, &exited, &kernel, &user);
    CloseHandle(process);
    if (!live) return {};
    return std::string(pid) + ':' + std::to_string((static_cast<std::uint64_t>(created.dwHighDateTime) << 32) |
                                                    created.dwLowDateTime);
}
} // namespace chart::platform
#else
namespace chart::platform {
std::FILE* openStream(const fs::path& path, const char* mode) { return std::fopen(path.c_str(), mode); }
#ifdef __linux__
void startWriteback(int fd, std::uint64_t offset, std::uint64_t size) {
    (void)::sync_file_range(fd, static_cast<off64_t>(offset), static_cast<off64_t>(size), SYNC_FILE_RANGE_WRITE);
}
void dropCache(int fd, std::uint64_t offset, std::uint64_t size) {
    (void)::posix_fadvise(fd, static_cast<off_t>(offset), static_cast<off_t>(size), POSIX_FADV_DONTNEED);
}
void readAhead(int fd, std::uint64_t offset, std::uint64_t size) {
    (void)::posix_fadvise(fd, static_cast<off_t>(offset), static_cast<off_t>(size), POSIX_FADV_WILLNEED);
}
void awaitWriteback(int fd, std::uint64_t offset, std::uint64_t size) {
    (void)::sync_file_range(fd, static_cast<off64_t>(offset), static_cast<off64_t>(size), SYNC_FILE_RANGE_WAIT_BEFORE);
}
FilesystemSync::FilesystemSync(const fs::path& directory)
    : file_(platform::open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) {
    if (file_ < 0) throw std::system_error(errno, std::generic_category(), "Open " + directory.string());
}
FilesystemSync::~FilesystemSync() { platform::close(file_); }
void FilesystemSync::sync() {
    while (::syncfs(file_) != 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "Save files");
    }
}
#else
void startWriteback(int, std::uint64_t, std::uint64_t) {}
void dropCache(int, std::uint64_t, std::uint64_t) {}
void readAhead(int, std::uint64_t, std::uint64_t) {}
void awaitWriteback(int, std::uint64_t, std::uint64_t) {}
FilesystemSync::FilesystemSync(const fs::path&) {}
FilesystemSync::~FilesystemSync() = default;
void FilesystemSync::sync() {}
#endif
void initializeRuntime() {
    // The Debian package ships its own GDAL, whose tables must come from the same version.
    const auto table = packagedFile("gdal/s57attributes.csv", {});
    if (!table.empty()) ::setenv("GDAL_DATA", table.parent_path().c_str(), 1);
}
void lowerThreadPriority() { (void)::nice(10); }
bool interactiveConsole() { return ::isatty(STDIN_FILENO) && ::isatty(STDOUT_FILENO); }
std::uint64_t physicalMemory() {
    const auto pages = ::sysconf(_SC_PHYS_PAGES);
    const auto size = ::sysconf(_SC_PAGESIZE);
    return pages > 0 && size > 0 ? static_cast<std::uint64_t>(pages) * size : 0;
}
fs::path executablePath() {
    std::error_code error;
    return fs::read_symlink("/proc/self/exe", error);
}
std::string processStamp(std::string_view pid) {
    static const std::string boot = [] {
        std::ifstream in("/proc/sys/kernel/random/boot_id");
        std::string value;
        in >> value;
        return value;
    }();
    if (pid.empty() || pid.find_first_not_of("0123456789") != std::string_view::npos) return {};
    std::ifstream input("/proc/" + std::string(pid) + "/stat");
    std::string line;
    if (!std::getline(input, line)) return {};
    const auto close = line.rfind(')');
    if (close == std::string::npos) return {};
    std::istringstream fields(line.substr(close + 1));
    std::string field;
    for (int number = 3; number <= 22; ++number) {
        if (!(fields >> field) || (number == 3 && (field == "Z" || field == "X"))) return {};
    }
    return std::string(pid) + ':' + field + ':' + boot;
}
} // namespace chart::platform
#endif

namespace chart::platform {
std::error_code writeNewFile(const fs::path& path, std::string_view contents) {
    auto temporary = path;
    temporary += ".tmp-" + std::to_string(std::random_device{}());
    // Exclusive creation also protects a pre-existing temporary path.
    auto out = openStream(temporary, "wbx");
    if (!out) return {errno, std::generic_category()};
    const bool written = std::fwrite(contents.data(), 1, contents.size(), out) == contents.size();
    const bool closed = std::fclose(out) == 0;
    std::error_code error;
    if (!written || !closed) {
        error = std::make_error_code(std::errc::io_error);
    } else {
#ifdef _WIN32
        if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) return {};
        error = {static_cast<int>(GetLastError()), std::system_category()};
#elif defined(__linux__) && defined(RENAME_NOREPLACE)
        if (::renameat2(AT_FDCWD, temporary.c_str(), AT_FDCWD, path.c_str(), RENAME_NOREPLACE) == 0) return {};
        error = {errno, std::generic_category()};
#else
        fs::create_hard_link(temporary, path, error);
#endif
    }
    std::error_code ignored;
    fs::remove(temporary, ignored);
    return error;
}

void syncDirectory(const fs::path& directory) {
    const int fd = platform::open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int error = fd < 0 ? errno : 0;
    while (!error && platform::fsync(fd) != 0) {
        if (errno != EINTR) error = errno;
    }
    if (fd >= 0) platform::close(fd);
    if (error) throw std::system_error(error, std::generic_category(), "Sync " + directory.string());
}

fs::path packagedFile(std::string_view name, std::initializer_list<fs::path> fallbacks) {
    std::error_code error;
    const auto executable = executablePath();
    if (executable.is_absolute()) {
        const auto bin = executable.parent_path();
        for (const auto& root : {bin / "chart_api", bin.parent_path() / "share/chart_api",
                                 bin.parent_path() / "share/bbn-chartplotter"}) {
            const auto file = root / name;
            if (fs::is_regular_file(file, error)) return file;
        }
    }
    for (const auto& file : fallbacks) {
        if (fs::is_regular_file(file, error)) return file;
    }
    return {};
}

} // namespace chart::platform
