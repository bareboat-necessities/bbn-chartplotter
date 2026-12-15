// Restage the same prepared model through FeatureStore, including FTS and R-tree writes.
#include "versions.hpp"
#include <chrono>
#include <iostream>

int main(int argc, char** argv) {
    using namespace chart;
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;
    if (argc != 3 || fs::file_size(argv[2]) > 16384) return 2;
    FeatureStore source(argv[1], FeatureStore::Mode::readOnly);
    FeatureStore scratch(argv[2]);
    const auto keys = versions(argv[1]);
    const auto inventory = fs::path(argv[1]).parent_path() / "chart-inventory.sqlite";
    scratch.bindInventory(inventory);
    std::uintmax_t wal{};
    const auto begin = Clock::now();
    for (const auto& key : keys) {
        scratch.stage(key, source.records(key).value());
        wal = std::max(wal, fs::file_size(std::string(argv[2]) + "-wal"));
    }
    const auto seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    std::cout << "{\"restage_s\":" << seconds << ",\"wal\":" << wal << "}\n";
}
