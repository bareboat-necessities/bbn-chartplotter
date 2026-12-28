#pragma once
#include <cstdint>
namespace chart_api::chart {
struct GeometryActivity {
    std::uint64_t chartUploads{};
    std::uint64_t chartRasterUploads{};
    std::uint64_t chartRasterUploadBytes{};
    std::uint64_t reliefUploads{};
    std::uint64_t overlayUploads{};
    std::uint64_t overlayRebuiltMeshes{};
    std::uint64_t overlayRebuiltVertices{};
    std::uint64_t overlayVertexUploadBytes{};
    std::uint64_t overlayImageUploadBytes{};
    std::uint64_t overlayDrawCalls{};
    double overlayUpdateMilliseconds{};
    double overlayProjectionMilliseconds{};
};

} // namespace chart_api::chart
