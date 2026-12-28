// Copyright (c) 2026 Mikhail Grushinskiy
#include "packs/integrity_vfs.hpp"

#ifdef __linux__
#include "platform/files.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <new>

namespace chart_api::packs {
namespace chart = ::chart;
namespace {

namespace platform = chart::platform;

constexpr sqlite3_int64 window = 2 << 20;
// Overflow chains and pointer maps make a descending scan skip a few pages.
constexpr sqlite3_int64 stride = 64 << 10;

sqlite3_vfs* base{};
int stateOffset{};

// Stored behind the file object of the default VFS, whose method table is
// copied to replace two entries.
struct Scan {
    sqlite3_io_methods methods;
    const sqlite3_io_methods* original;
    int hints{-1};
    sqlite3_int64 previous{}, requested{};

    void before(sqlite3_int64 offset) {
        const auto step = previous - offset;
        previous = offset;
        if (step <= 0 || step > stride) return;
        // Requested bytes reach down to this offset. Start over elsewhere.
        if (offset < requested || offset - requested > window) requested = offset;
        if (offset - requested > window / 2) return;
        const auto start = std::max<sqlite3_int64>(0, requested - window);
        if (start == requested) return;
        platform::readAhead(hints, static_cast<std::uint64_t>(start), static_cast<std::uint64_t>(requested - start));
        requested = start;
    }
};

Scan& scan(sqlite3_file* file) {
    return *std::launder(reinterpret_cast<Scan*>(reinterpret_cast<char*>(file) + stateOffset));
}

int readPage(sqlite3_file* file, void* data, int size, sqlite3_int64 offset) {
    auto& state = scan(file);
    state.before(offset);
    return state.original->xRead(file, data, size, offset);
}

int closeFile(sqlite3_file* file) {
    auto& state = scan(file);
    const int status = state.original->xClose(file);
    // Closing any descriptor drops the POSIX locks of this process, so do it last.
    platform::close(state.hints);
    return status;
}

int openFile(sqlite3_vfs*, const char* name, sqlite3_file* file, int flags, int* opened) {
    const int status = base->xOpen(base, name, file, flags, opened);
    if (status != SQLITE_OK || !file->pMethods || !name || !(flags & SQLITE_OPEN_MAIN_DB)) return status;
    const int hints = platform::open(name, O_RDONLY | O_CLOEXEC);
    if (hints < 0) return status;
    auto* state = new (reinterpret_cast<char*>(file) + stateOffset) Scan{*file->pMethods, file->pMethods, hints};
    state->methods.xRead = readPage;
    state->methods.xClose = closeFile;
    file->pMethods = &state->methods;
    return status;
}

} // namespace

const char* integrityVfs() {
    static const char* const name = []() -> const char* {
        base = sqlite3_vfs_find(nullptr);
        if (!base) return nullptr;
        constexpr int alignment = alignof(Scan);
        stateOffset = (base->szOsFile + alignment - 1) / alignment * alignment;
        static sqlite3_vfs vfs = *base;
        vfs.pNext = nullptr;
        vfs.zName = "chart_api-integrity";
        vfs.szOsFile = stateOffset + static_cast<int>(sizeof(Scan));
        vfs.xOpen = openFile;
        return sqlite3_vfs_register(&vfs, 0) == SQLITE_OK ? vfs.zName : nullptr;
    }();
    return name;
}

} // namespace chart_api::packs
#else
namespace chart_api::packs {
const char* integrityVfs() { return nullptr; }
} // namespace chart_api::packs
#endif
