#include <chart_api/chart/durable_file.hpp>
#include "cache/cache_file.hpp"
#include "platform/files.hpp"

namespace chart {
namespace {
void syncParent(const std::filesystem::path &file) {
    platform::syncDirectory(file.has_parent_path() ? file.parent_path() : ".");
}
} // namespace

void saveDurableFile(const std::filesystem::path &file, std::string_view contents) {
    publishFile(file, {{reinterpret_cast<const std::uint8_t *>(contents.data()), contents.size()}}, true);
    syncParent(file);
}
void removeDurableFile(const std::filesystem::path &file) {
    std::filesystem::remove(file);
    syncParent(file);
}
}
