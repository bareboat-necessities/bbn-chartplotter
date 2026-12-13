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
layout(location = 2) out float shoreline;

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

struct SurfaceSample {
    float projected;
    float elevation;
    float shoreline;
};

SurfaceSample surfaceAt(ivec2 grid) {
    vec3 packed = sampleAt(grid);
    float z = metres(packed);
    // Elevation gives the distance from the zero contour for standard
    // heightfields. Explicit material always controls the sign, including
    // land below zero and water or drying areas above zero.
    float shorelineValue = z;
    if (packed.z == 1.0) shorelineValue = max(abs(z), 1.0);
    if (packed.z == 2.0 || packed.z == 3.0) shorelineValue = -abs(z);
    return SurfaceSample(projectedHeight(z), z, shorelineValue);
}

SurfaceSample sharedEdge(ivec2 grid, ivec2 axis, uint stride, SurfaceSample sampleValue) {
    int coordinate = grid.x * axis.x + grid.y * axis.y;
    int offset = coordinate % int(stride);
    if (offset == 0) return sampleValue;
    SurfaceSample before = surfaceAt(grid - axis * offset);
    SurfaceSample after = surfaceAt(grid + axis * (int(stride) - offset));
    float fraction = float(offset) / float(stride);
    return SurfaceSample(mix(before.projected, after.projected, fraction),
                         mix(before.elevation, after.elevation, fraction),
                         mix(before.shoreline, after.shoreline, fraction));
}

void main() {
    int knots = int(view.intervals + 1u);
    ivec2 grid = ivec2(gl_VertexIndex % knots, gl_VertexIndex / knots);
    SurfaceSample sampleValue = surfaceAt(grid);
    float z = sampleValue.elevation;
    if (grid.y == view.gridBounds.y && view.edgeSteps.x > 1u) {
        sampleValue = sharedEdge(grid, ivec2(1, 0), view.edgeSteps.x, sampleValue);
    } else if (grid.x == view.gridBounds.z && view.edgeSteps.y > 1u) {
        sampleValue = sharedEdge(grid, ivec2(0, 1), view.edgeSteps.y, sampleValue);
    } else if (grid.y == view.gridBounds.w && view.edgeSteps.z > 1u) {
        sampleValue = sharedEdge(grid, ivec2(1, 0), view.edgeSteps.z, sampleValue);
    } else if (grid.x == view.gridBounds.x && view.edgeSteps.w > 1u) {
        sampleValue = sharedEdge(grid, ivec2(0, 1), view.edgeSteps.w, sampleValue);
    }
    float height = sampleValue.projected;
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
    elevation = sampleValue.elevation;
    shoreline = sampleValue.shoreline;
}
