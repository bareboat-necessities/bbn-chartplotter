#pragma once
#include <filesystem>
#include <string_view>

namespace chart {
// Atomic replacement with a durable directory entry, for application state.
void saveDurableFile(const std::filesystem::path &file, std::string_view contents);
void removeDurableFile(const std::filesystem::path &file);
}
