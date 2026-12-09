/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <vector>

namespace harbor {

// Codes shared with terrain.frag and stored in the mesh cache.
enum class VertexMaterial {
    water = 0,
    land = 1,
    depthFeature = 2,
    elevationFeature = 3,
    clearanceFeature = 4,
    unknownDepthFeature = 5,
    depthLimitFeature = 6
};

constexpr float materialCode(VertexMaterial material) {
    return static_cast<float>(material);
}

constexpr bool isTerrainMaterial(float material) {
    return material == materialCode(VertexMaterial::water) ||
        material == materialCode(VertexMaterial::land);
}

struct Vertex {
    // Local metres: east, up from chart datum, south.
    float x, y, z;
    float nx, ny, nz;
    float material;
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
};

} // namespace harbor
