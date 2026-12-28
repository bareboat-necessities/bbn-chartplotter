/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "platform/files.hpp"
#include "platform/long_path.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include <array>
#include <cerrno>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
namespace platform = chart::platform;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
int main() {
    auto pattern = (fs::temp_directory_path() / "chart_api-platform-XXXXXX").string();
    if (!platform::mkdtemp(pattern.data())) return 1;
    const fs::path root(pattern);
    try {
#ifdef _WIN32
        const auto deep = root / std::string(90, 'a') / "dataset-generations" / std::string(64, 'b') /
                          "p/18-0123456789abcdef/m" / (std::string(64, 'c') + ".mesh");
        const auto member = platform::extendedPath(deep);
        expect(member.native().size() > 260 && member.native().find(L'/') == std::wstring::npos &&
               member == platform::extendedPath(member), "Invalid extended member path");
        fs::create_directories(member.parent_path());
        const auto file = platform::open(member, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW);
        expect(file >= 0 && platform::close(file) == 0, "Cannot create a long chart member");
        platform::FileInfo info{};
        expect(platform::lstat(member, &info) == 0 && S_ISREG(info.st_mode), "Cannot verify a long chart member");
        fs::remove_all(platform::extendedPath(root / std::string(90, 'a')));
#endif
        const auto lockPath = root / "new profile" / "provider" / "chart.zip.lock";
        {
            const chart::CacheLock lock(lockPath, {});
            expect(fs::is_regular_file(lockPath), "Cold cache lock did not create its parent");
        }
        const auto path = root / "test.bin";
        const std::array<std::uint8_t, 4> original{0, 10, 13, 255};
        chart::publishFile(path, {original}, true);
        expect(chart::readWholeFile(path, 4) == std::vector<std::uint8_t>(original.begin(), original.end()),
               "Binary publication failed");
        const auto alias = root / "alias.bin";
        fs::create_hard_link(path, alias);
        platform::FileInfo linked{};
        expect(platform::stat(path, &linked) == 0 && linked.st_nlink == 2, "Hard link count mismatch");
        expect(platform::unlink(alias) == 0, "Unlink failed");
        const int first = platform::open(path, O_RDONLY | O_CLOEXEC);
        const int second = platform::open(path, O_RDONLY | O_CLOEXEC);
        expect(first >= 0 && second >= 0, "Open failed");
        platform::FileInfo a{}, b{};
        expect(platform::fstat(first, &a) == 0 && platform::stat(path, &b) == 0 &&
               a.st_ino == b.st_ino && a.st_dev == b.st_dev && a.st_size == 4,
               "File identity mismatch");
        expect(platform::flock(first, LOCK_SH | LOCK_NB) == 0 &&
               platform::flock(second, LOCK_SH | LOCK_NB) == 0, "Shared lock failed");
        const int third = platform::open(path, O_RDONLY | O_CLOEXEC);
        expect(third >= 0 && platform::flock(third, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK,
               "Exclusive lock must wait for readers");
        platform::close(first);
        platform::close(second);
        expect(platform::flock(third, LOCK_EX | LOCK_NB) == 0, "Lock not released");
        std::array<std::uint8_t, 2> read{};
        expect(platform::pread(third, read.data(), read.size(), 2) == 2 &&
               read[0] == 13 && read[1] == 255, "Positional read failed");
        platform::close(third);
        const std::array<std::uint8_t, 1> replacement{37};
        chart::publishFile(path, {replacement}, true);
        expect(chart::readWholeFile(path, 4) == std::vector<std::uint8_t>{37}, "Replacement failed");
        expect(!platform::executablePath().empty() && platform::physicalMemory() > 0 &&
               !platform::processStamp(std::to_string(platform::getpid())).empty(), "Host discovery failed");
        fs::remove_all(root);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        fs::remove_all(root);
        return 1;
    }
}
