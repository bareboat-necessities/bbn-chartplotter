// Exercise the public collector and re-ingest on a private copy made by retire.py.
#include "versions.hpp"
#include <algorithm>

int main(int argc, char** argv) {
    using namespace chart;
    if (argc != 5 || std::filesystem::equivalent(argv[1], argv[2])) return 2;
    const auto keys = versions(argv[1]);
    const auto it = std::ranges::find(keys, argv[3], &DatasetVersionRef::fingerprint);
    if (it == keys.end()) return 3;
    FeatureStore scratch(argv[2]);
    if (std::string_view(argv[4]) == "retire") {
        return scratch.collectRetired(it->fingerprint) && !scratch.records(*it) ? 0 : 4;
    }
    if (std::string_view(argv[4]) != "reinstall") return 5;
    FeatureStore source(argv[1], FeatureStore::Mode::readOnly);
    scratch.stage(*it, source.records(*it).value());
    return scratch.records(*it) ? 0 : 6;
}
