// Linux/glibc. Run in a fresh process with the same local catalog on both builds.
// Link against chart-data like provider-catalog-tests. -DORIGINAL uses the old adapter.
#include "downloader/osea_catalog.hpp"
#include "util/xxhash64.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <malloc.h>
#include <new>
#include <set>
#include <sys/resource.h>

namespace {
std::size_t live{}, requested{}, allocated{}, peak{}, calls{};
struct alignas(std::max_align_t) Header { std::size_t bytes; };
}
void* operator new(std::size_t n) {
    if (n > SIZE_MAX - sizeof(Header)) throw std::bad_alloc();
    auto* p = static_cast<Header*>(std::malloc(sizeof(Header) + n));
    if (!p) throw std::bad_alloc();
    p->bytes = n;
    ++calls;
    ++live;
    requested += n;
    peak = std::max(peak, requested);
    allocated += malloc_usable_size(p) - sizeof(Header);
    return p + 1;
}
void operator delete(void* ptr) noexcept {
    if (!ptr) return;
    auto* p = static_cast<Header*>(ptr) - 1;
    allocated -= malloc_usable_size(p) - sizeof(Header);
    requested -= p->bytes;
    --live;
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }

int main(int argc, char** argv) {
    using namespace chart;
    if (argc != 2) return 2;
    const auto initial = requested, objects = live, usable = allocated;
    const auto start = std::chrono::steady_clock::now();
    auto cells = readOseaCatalogue(argv[1], {});
    ProviderCatalogue table;
    for (auto& cell : cells) {
        auto id = cell.id();
        if (!table.emplace(std::move(id), std::move(cell)).second) return 3;
    }
    cells = {};
    cells.shrink_to_fit();
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-start).count();
    const auto retained = requested-initial, slack = allocated-usable-retained, count = live-objects;
    const auto high = peak, total = calls;
    rusage r{};
    getrusage(RUSAGE_SELF, &r);
    std::ifstream mem("/proc/self/smaps_rollup");
    std::string line;
    long pss{};
    while (std::getline(mem, line)) if (std::sscanf(line.c_str(), "Pss: %ld", &pss) == 1) break;
    std::set<std::string> packs;
    Xxh64 hash;
    auto add = [&](std::string_view v) { hash.add(v.data(), v.size()); };
    for (const auto& [id, cell] : table) {
        add(id);
#ifdef ORIGINAL
        packs.insert(cell.packageId);
        add(cell.packageId);
        add(cell.packageUrl);
        add(cell.packageVersion);
        const auto size = cell.packageBytes;
#else
        packs.insert(cell.archiveId());
        add(cell.archiveId());
        add(cell.downloadUrl());
        add(cell.version());
        const auto size = cell.downloadBytes();
#endif
        hash.add(&size, sizeof(size));
        hash.add(&cell.osea->offset, sizeof(cell.osea->offset));
        hash.add(&cell.osea->length, sizeof(cell.osea->length));
        hash.add(&cell.osea->display, sizeof(Bounds));
        hash.add(&cell.coverage[0], sizeof(Bounds));
    }
    std::cout << table.size() << ' ' << packs.size() << ' ' << table.bucket_count() << ' ' << count
              << ' ' << retained << ' ' << slack << ' ' << high << ' ' << total << ' ' << ms
              << ' ' << r.ru_maxrss << ' ' << pss << ' ' << hash.value() << '\n';
}
