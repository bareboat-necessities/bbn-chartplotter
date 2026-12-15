// Same retention limit, generation and sample error as verifyErrorCertificates().
#include "terrain/terrain_store.hpp"

int main(int argc, char** argv) {
    using namespace chart;
    if (argc != 2 || std::filesystem::exists(argv[1])) return 2;
    TerrainStore store(argv[1]);
    std::vector<TerrainCertificateEntry> rows;
    for (int x = 0; x < 8192; ++x) {
        rows.push_back({"world-generation-1", {14, x, 0},
                        {.surface = TerrainSurface::water, .maximumError = 3.5, .rmsError = 0.15,
                         .maximumParentSpan = 7, .minimumMagnitude = 2000, .maximumMagnitude = 2300,
                         .maximumSlope = 0.005, .maximumSlopeError = 0.002}});
    }
    return store.writeCertificates(rows) ? 0 : 1;
}
