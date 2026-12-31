#include <chart_api/chart/durable_file.hpp>
#include "cache/cache_file.hpp"
#include "platform/files.hpp"

namespace chart {
void saveDurableFile(const std::filesystem::path &file, std::string_view contents) {
    publishFile(file, {{reinterpret_cast<const std::uint8_t *>(contents.data()), contents.size()}}, true);
    platform::syncDirectory(file.parent_path());
}
void removeDurableFile(const std::filesystem::path &file) {
    std::filesystem::remove(file);
    platform::syncDirectory(file.parent_path());
}
}
