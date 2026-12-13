#version 450

layout(set = 0, binding = 0) uniform sampler2D heights;
layout(set = 1, binding = 0) uniform sampler2D parentHeights;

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
    uint edgeModes;
    vec2 lodEyeOffset;
    float lodEyeHeight;
    float inverseLodEnd;
    float admissionMorph;
    uint edgeAdmissions;
    float lodWorldWidth;
    float lodMorphStart;
} view;

layout(location = 0) out vec3 slopeNormal;
layout(location = 1) out float elevation;
layout(location = 2) out float shoreline;

vec3 sampleAt(sampler2D tile, ivec2 grid) {
    return round(texelFetch(tile, grid + ivec2(1), 0).rgb * 255.0);
}

float metres(vec3 packed) {
    return packed.x + packed.y * 256.0 - 32768.0;
}

uint cornerIndex(bool west, bool north) {
    if (north) return west ? 0u : 1u;
    return west ? 3u : 2u;
}

float sideAdmission(uint side) {
    return float((view.edgeAdmissions >> (8u * side)) & 255u) / 255.0;
}

float cornerAdmission(uint corner) {
    // The four shared corner admissions fit in spare bits of the existing
    // push constants. The low eight bits of edgeModes remain edge modes.
    uint packed = corner == 0u ? view.flags >> 17u : view.edgeModes >> (8u * corner);
    return float(packed & 255u) / 255.0;
}

bool joinedSide(uint side) {
    return ((view.flags >> (9u + side)) & 1u) != 0u;
}

bool joinedCorner(uint corner) {
    return ((view.flags >> (13u + corner)) & 1u) != 0u;
}

// The CPU normalizer uses the same four-interval fallback blend.
const int regionalTransitionIntervals = 4;

float fallbackRegionalWeight(int distance) {
    // Keep the boundary knot and the samples used for its normal canonical
    // when the next draw cannot expose the same native elevations.
    return distance <= 1 ? 0.0 : smoothstep(0.0, float(regionalTransitionIntervals), float(distance));
}

float regionalWeight(ivec2 grid, int intervals) {
    bool west = grid.x <= intervals / 2;
    bool north = grid.y <= intervals / 2;
    int dx = west ? grid.x : intervals - grid.x;
    int dy = north ? grid.y : intervals - grid.y;
    if (min(dx, dy) >= regionalTransitionIntervals) return 0.0;
    float x = fallbackRegionalWeight(dx);
    float y = fallbackRegionalWeight(dy);
    float current = min(x, y);

    uint sideX = west ? 3u : 1u;
    uint sideY = north ? 0u : 2u;
    uint corner = cornerIndex(west, north);
    float joinX = joinedSide(sideX) ? 1.0 - sideAdmission(sideX) : 0.0;
    float joinY = joinedSide(sideY) ? 1.0 - sideAdmission(sideY) : 0.0;
    float joinCorner = joinedCorner(corner) ? 1.0 - cornerAdmission(corner) : 0.0;
    // A closed junction limits both neighbouring draws to the same taper
    // along their shared edge. A joined junction uses one phase for all four.
    float target = min(min(mix(x, 1.0, joinX), mix(y, 1.0, joinY)),
                       mix(max(x, y), 1.0, joinCorner));
    // The top half of the texture already contains the fallback blend.
    return clamp((target - current) / (1.0 - current), 0.0, 1.0);
}

float joinedHeight(sampler2D tile, ivec2 grid, float fallback) {
    int side = textureSize(tile, 0).x;
    float weight = regionalWeight(grid, side - 3);
    if (weight == 0.0) return fallback;
    // The second half holds point samples from the native raster.
    float native = metres(sampleAt(tile, grid + ivec2(0, side)));
    return native == -32768.0 ? fallback : round(mix(fallback, native, weight));
}

float sampleHeight(sampler2D tile, ivec2 grid, float fallback, bool joined) {
    float height = metres(sampleAt(tile, grid));
    if (joined) height = joinedHeight(tile, grid, height);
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

SurfaceSample surfaceAt(sampler2D tile, ivec2 grid, bool joined) {
    vec3 packed = sampleAt(tile, grid);
    float fallback = metres(packed);
    float z = joined ? joinedHeight(tile, grid, fallback) : fallback;
    // Elevation gives the distance from the zero contour for standard
    // heightfields. Explicit material always controls the sign, including
    // land below zero and water or drying areas above zero.
    float shorelineValue = z;
    if (z == fallback) {
        if (packed.z == 1.0) shorelineValue = max(abs(z), 1.0);
        if (packed.z == 2.0 || packed.z == 3.0) shorelineValue = -abs(z);
    }
    return SurfaceSample(projectedHeight(z), z, shorelineValue);
}

SurfaceSample blendSurface(SurfaceSample from, SurfaceSample to, float factor) {
    return SurfaceSample(mix(from.projected, to.projected, factor),
                         mix(from.elevation, to.elevation, factor),
                         mix(from.shoreline, to.shoreline, factor));
}

vec3 normalAt(sampler2D tile, ivec2 grid, float z, float step, bool joined) {
    float west = sampleHeight(tile, grid + ivec2(-1, 0), z, joined);
    float east = sampleHeight(tile, grid + ivec2(1, 0), z, joined);
    float north = sampleHeight(tile, grid + ivec2(0, -1), z, joined);
    float south = sampleHeight(tile, grid + ivec2(0, 1), z, joined);
    return vec3(vec2(west - east, south - north) / (2.0 * step),
                1.0 / (exaggeration(z) * view.groundToMercator));
}

ivec2 quadrantOrigin(uint quadrant, int halfIntervals) {
    return ivec2(int(quadrant & 1u), int(quadrant >> 1u)) * halfIntervals;
}

float morphAmount(ivec2 grid, vec2 offset, int intervals) {
    if (view.inverseLodEnd == 0.0) return 0.0;
    vec2 delta = offset - view.lodEyeOffset;
    delta.x -= roundEven(delta.x / view.lodWorldWidth) * view.lodWorldWidth;
    float distance = length(vec3(delta, view.lodEyeHeight) * view.inverseLodEnd);
    float morph = clamp((distance - view.lodMorphStart) / (1.0 - view.lodMorphStart), 0.0, 1.0);

    uint quadrant = (view.flags >> 4u) & 7u;
    bool whole = quadrant == 4u;
    ivec2 minimum = whole ? ivec2(0) : quadrantOrigin(quadrant, intervals / 2);
    ivec2 maximum = minimum + ivec2(whole ? intervals : intervals / 2);
    if (whole && (grid.x == minimum.x || grid.x == maximum.x) &&
                 (grid.y == minimum.y || grid.y == maximum.y)) {
        uint corner = cornerIndex(grid.x == minimum.x, grid.y == minimum.y);
        if (joinedCorner(corner)) return max(morph, cornerAdmission(corner));
    }
    int side = -1;
    if (grid.y == minimum.y) side = 0;
    else if (grid.x == maximum.x) side = 1;
    else if (grid.y == maximum.y) side = 2;
    else if (grid.x == minimum.x) side = 3;
    if (side < 0) return max(morph, view.admissionMorph);

    // The coarser side stays on its own lattice while the finer side
    // collapses onto it. Equal-resolution sides share their admission rate.
    uint mode = (view.edgeModes >> (2u * uint(side))) & 3u;
    if (mode == 1u) return 1.0;
    if (mode == 2u) return 0.0;
    return max(morph, sideAdmission(uint(side)));
}

void main() {
    int knots = textureSize(heights, 0).x - 2;
    ivec2 grid = ivec2(gl_VertexIndex % knots, gl_VertexIndex / knots);
    vec2 offset = view.origin + vec2(grid.x, -grid.y) * view.step;
    float morph = morphAmount(grid, offset, knots - 1);
    bool joined = ((view.flags >> 9u) & 255u) != 0u;
    SurfaceSample sampleValue = surfaceAt(heights, grid, joined);
    if (morph < 1.0) slopeNormal = normalAt(heights, grid, sampleValue.elevation, view.step, joined);
    if (morph > 0.0) {
        ivec2 odd = grid % 2;
        uint childPosition = (view.flags >> 7u) & 3u;
        ivec2 parentGrid = quadrantOrigin(childPosition, (knots - 1) / 2) + grid / 2;
        SurfaceSample target = surfaceAt(parentHeights, parentGrid, false);
        vec3 targetNormal = normalAt(parentHeights, parentGrid, target.elevation, 2.0 * view.step, false);
        offset -= vec2(odd.x, -odd.y) * (view.step * morph);
        sampleValue = blendSurface(sampleValue, target, morph);
        slopeNormal = morph == 1.0 ? targetNormal : mix(slopeNormal, targetNormal, morph);
    }
    float height = sampleValue.projected;
    float distance = dot(offset, view.forward);
    vec2 projected = vec2(dot(offset, view.right), distance * view.cosine + height * view.sine);
    float depth = 0.5 + (distance * view.sine - height * view.cosine) * view.depthScale;
    gl_Position = vec4(projected * view.worldToClip, depth, 1.0);

    elevation = sampleValue.elevation;
    shoreline = sampleValue.shoreline;
}
