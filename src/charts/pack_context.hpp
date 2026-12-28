#pragma once
#include <filesystem>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace chart {
class InventoryStore;
namespace pack_roots_detail {
struct Box { double west, east, south, north; };
using Extents = std::map<std::filesystem::path, std::vector<Box>>;
using InventoryEntry = std::pair<std::filesystem::path, std::shared_ptr<InventoryStore>>;
using Regions = std::map<std::filesystem::path, std::shared_ptr<const std::string>>;
struct Registry {
    Regions regions;
    Extents extents;
    std::list<InventoryEntry> inventories;
    std::size_t generation{};
    std::mutex mutex;
    std::vector<std::filesystem::path> roots;
};
}

// Native utilities use the default registry. Each engine supplies its own
// registry at its entry points and passes that handle to its worker threads.
using PackContext=std::shared_ptr<pack_roots_detail::Registry>;
inline PackContext& currentPacks() {
    static PackContext standalone=std::make_shared<pack_roots_detail::Registry>();
    thread_local PackContext context=standalone;
    return context;
}
class PackScope {
    PackContext before_;
public:
    explicit PackScope(PackContext context):before_(std::exchange(currentPacks(),std::move(context))){}
    PackScope(const PackScope&)=delete;
    ~PackScope(){currentPacks()=std::move(before_);}
};
}
