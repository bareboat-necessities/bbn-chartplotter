#version 450

layout(set = 0, binding = 0) uniform sampler2D heights;

layout(push_constant) uniform TerrainView {
    vec2 origin;
    vec2 right;
    vec2 forward;
    vec2 worldToClip;
    float step;
    float cosine;
    float sine;
    float depthScale;
    float groundToMercator;
    float heightLimit;
    float landExaggeration;
    float depthExaggeration;
    vec3 sunDirection;
    float shading;
    float opacity;
    float paletteLight;
    uint flags;
    uint intervals;
    uvec4 edgeSteps;
    ivec4 gridBounds;
} view;

layout(location = 0) out vec3 slopeNormal;
layout(location = 1) out float elevation;
layout(location = 2) out float landCoverage;

vec3 sampleAt(ivec2 grid) {
    return round(texelFetch(heights, grid + ivec2(1), 0).rgb * 255.0);
}

float metres(vec3 packed) {
    return packed.x + packed.y * 256.0 - 32768.0;
}

float sampleHeight(ivec2 grid, float fallback) {
    float height = metres(sampleAt(grid));
    return height == -32768.0 ? fallback : height;
}

float exaggeration(float elevationValue) {
    return elevationValue < 0.0 ? view.depthExaggeration : view.landExaggeration;
}

float projectedHeight(float elevationValue) {
    if ((view.flags & 4u) != 0u) return 0.0;
    float height = elevationValue * exaggeration(elevationValue) * view.groundToMercator;
    float limit = view.heightLimit * 0.5;
    if (abs(height) <= limit) return height;
    return sign(height) * (limit + limit * (1.0 - exp(-(abs(height) - limit) / limit)));
}

float sharedEdgeHeight(ivec2 grid, ivec2 axis, uint stride, float height) {
    int coordinate = grid.x * axis.x + grid.y * axis.y;
    int offset = coordinate % int(stride);
    if (offset == 0) return projectedHeight(height);
    float before = projectedHeight(sampleHeight(grid - axis * offset, height));
    float after = projectedHeight(sampleHeight(grid + axis * (int(stride) - offset), height));
    return mix(before, after, float(offset) / float(stride));
}

void main() {
    int knots = int(view.intervals + 1u);
    ivec2 grid = ivec2(gl_VertexIndex % knots, gl_VertexIndex / knots);
    vec3 sampleValue = sampleAt(grid);
    float z = metres(sampleValue);
    float height = projectedHeight(z);
    if (grid.y == view.gridBounds.y && view.edgeSteps.x > 1u) {
        height = sharedEdgeHeight(grid, ivec2(1, 0), view.edgeSteps.x, z);
    } else if (grid.x == view.gridBounds.z && view.edgeSteps.y > 1u) {
        height = sharedEdgeHeight(grid, ivec2(0, 1), view.edgeSteps.y, z);
    } else if (grid.y == view.gridBounds.w && view.edgeSteps.z > 1u) {
        height = sharedEdgeHeight(grid, ivec2(1, 0), view.edgeSteps.z, z);
    } else if (grid.x == view.gridBounds.x && view.edgeSteps.w > 1u) {
        height = sharedEdgeHeight(grid, ivec2(0, 1), view.edgeSteps.w, z);
    }
    vec2 offset = view.origin + vec2(grid.x, -grid.y) * view.step;
    float distance = dot(offset, view.forward);
    vec2 projected = vec2(dot(offset, view.right), distance * view.cosine + height * view.sine);
    float depth = 0.5 + (distance * view.sine - height * view.cosine) * view.depthScale;
    gl_Position = vec4(projected * view.worldToClip, depth, 1.0);

    float west = sampleHeight(grid + ivec2(-1, 0), z);
    float east = sampleHeight(grid + ivec2(1, 0), z);
    float north = sampleHeight(grid + ivec2(0, -1), z);
    float south = sampleHeight(grid + ivec2(0, 1), z);
    slopeNormal = vec3(west - east, south - north,
                       (2.0 * view.step) / (exaggeration(z) * view.groundToMercator));
    elevation = z;
    landCoverage = sampleValue.z == 1.0 || (sampleValue.z == 0.0 && z > 0.0) ? 1.0 : 0.0;
}
