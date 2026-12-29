#version 450

layout(set = 0, binding = 0) uniform sampler2D heights;
layout(set = 1, binding = 0) uniform sampler2D parentHeights;
layout(set = 2, binding = 0) uniform sampler2D previousHeights;
layout(set = 3, binding = 0) uniform sampler2D previousParentHeights;

layout(push_constant) uniform TerrainView {
    vec2 origin;
    vec2 right;
    ivec2 startupOffset;
    vec2 worldToClip;
    float step;
    float cosine;
    float sine;
    float depthScale;
    float centerNorthing;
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
    uint patchAdmission;
    uint edgeAdmissions;
    ivec2 latticeOrigin;
} view;

// These values are shared with core/chart.hpp and terrain/terrain_lod.hpp.
const float lodWorldWidth = 40075016.68557849;
const float lodMorphStart = 0.75;

layout(location = 0) out vec3 slopeNormal;
layout(location = 1) out float elevation;
layout(location = 2) out float shoreline;
layout(location = 3) out vec4 surfacePosition;
layout(location = 4) out vec2 shoreNormal;
layout(location = 5) out float waterPlane;

vec4 sampleAt(sampler2D tile, ivec2 grid) {
    return round(texelFetch(tile, grid + ivec2(1), 0) * 255.0);
}

float metres(vec4 packed) {
    return packed.x + packed.y * 256.0 - 32768.0 + (packed.w - 128.0) * 0.01;
}

float sideAdmission(uint side) {
    return float((view.edgeAdmissions >> (8u * side)) & 255u) / 255.0;
}

float mercatorScale(float northing) {
    // The Web Mercator world spans [-pi, pi] in units of its radius.
    // Clamp only the halo samples beyond the world bounds.
    const float inverseEarthRadius = 1.0 / 6378137.0;
    const float pi = 3.141592653589793;
    // Match ReliefProjection and derive the projected span from the
    // vertical clip scale to share the same viewport geometry.
    float span = -2.0 / (view.worldToClip.y * max(0.5, view.cosine));
    float weight = 1.0 - 0.92 * smoothstep(3000000.0, 18000000.0, span);
    return mix(1.0, cosh(clamp(northing * inverseEarthRadius, -pi, pi)), weight);
}

float projectedHeight(float elevationValue, float localScale) {
    float exaggeration = elevationValue < 0.0 ? view.depthExaggeration : view.landExaggeration;
    float height = elevationValue * exaggeration * localScale;
    float limit = view.heightLimit * 0.5;
    if (abs(height) <= limit) return height;
    return sign(height) * (limit + limit * (1.0 - exp(-(abs(height) - limit) / limit)));
}

struct SurfaceSample {
    float projected;
    float elevation;
    float shoreline;
    float chartEdge;
    float waterPlane;
    vec2 shoreGradient;
};

SurfaceSample surfaceAt(sampler2D tile, ivec2 grid, float northing) {
    vec4 packed = sampleAt(tile, grid);
    float z = metres(packed);
    // Elevation gives the distance from the zero contour for standard
    // heightfields. Explicit material always controls the sign, including
    // land below zero and water or drying areas above zero.
    float shorelineValue = z;
    float material = mod(packed.z, 4.0);
    float distance = floor(packed.z / 4.0) / 40.0;
    if (material == 1.0) shorelineValue = max(abs(z), 1.0);
    if (material >= 2.0) shorelineValue = -abs(z);
    // Near a charted polygon use its signed distance, independent of the
    // depth on the wet side. Match terrainShoreline in renderer_overlays.
    if (distance > 0.0) shorelineValue = material == 1.0 ? distance : -distance;
    ivec2 size = textureSize(tile, 0);
    float plane = size.y > size.x ? metres(sampleAt(tile, grid + ivec2(0, size.x))) : 0.0;
    return SurfaceSample(projectedHeight(z, mercatorScale(northing)), z, shorelineValue, float(distance > 0.0), plane, vec2(0));
}

SurfaceSample blendSurface(SurfaceSample from, SurfaceSample to, float factor) {
    return SurfaceSample(mix(from.projected, to.projected, factor),
                         mix(from.elevation, to.elevation, factor),
                         mix(from.shoreline, to.shoreline, factor),
                         mix(from.chartEdge, to.chartEdge, factor),
                         mix(from.waterPlane, to.waterPlane, factor),
                         mix(from.shoreGradient, to.shoreGradient, factor));
}

float signedDistance(vec4 packed) {
    float distance = floor(packed.z / 4.0) / 40.0;
    if (distance == 0.0) distance = 1.5;
    return mod(packed.z, 4.0) == 1.0 ? distance : -distance;
}

float elevationAt(vec4 packed, float fallback) {
    float elevationValue = metres(packed);
    return elevationValue == -32768.0 ? fallback : elevationValue;
}

vec3 normalAt(sampler2D tile, ivec2 grid, inout SurfaceSample center, float step, float northing) {
    float z = center.elevation;
    // Differentiate actual displaced samples, including different land and
    // seabed stretches, local scale and the nonlinear height limit.
    float scale = mercatorScale(northing);
    vec4 w = sampleAt(tile, grid + ivec2(-1, 0));
    vec4 e = sampleAt(tile, grid + ivec2(1, 0));
    vec4 s = sampleAt(tile, grid + ivec2(0, 1));
    vec4 n = sampleAt(tile, grid + ivec2(0, -1));
    if (center.chartEdge > 0.0) {
        // Share normals across adjacent bank triangles. Use the same halo
        // as the height gradient, even across tile boundaries.
        center.shoreGradient = 0.5 * vec2(signedDistance(w) - signedDistance(e),
                                           signedDistance(s) - signedDistance(n));
    }
    vec2 left = vec2(elevationAt(w, z), elevationAt(s, z));
    vec2 right = vec2(elevationAt(e, z), elevationAt(n, z));
    float west = projectedHeight(left.x, scale);
    float east = projectedHeight(right.x, scale);
    float north = projectedHeight(right.y, mercatorScale(northing + step));
    float south = projectedHeight(left.y, mercatorScale(northing - step));
    // Keep z == 1 until fragment normalization. Gradients then interpolate
    // linearly when a source or parent surface contributes to the height.
    // A steep drop behind a crest must not light the opposite face when
    // more detail arrives. Limit the centered difference independently on
    // each axis to twice the smaller one-sided slope, zero at extrema.
    vec2 a = vec2(west, south) - center.projected;
    vec2 b = center.projected - vec2(east, north);
    vec2 mean = 0.5 * (a + b);
    vec2 bound = min(abs(a), abs(b));
    vec2 slope = (sign(a) + sign(b)) * min(0.5 * abs(mean), bound);
    // A small step beside a level run still needs a visible slope. Keep
    // the limiter at actual extrema and beside drops larger than a metre.
    // Compare in the same centimetre units as the CPU slope bound.
    vec2 jumpCm = round(100.0 * (abs(left - z) + abs(right - z)));
    vec2 oneSided = mix(slope, mean, equal(min(abs(left - z), abs(right - z)), vec2(0.0)));
    slope = mix(slope, oneSided, lessThanEqual(jumpCm, vec2(100.0)));
    return vec3(slope / step, 1.0);
}

vec3 normalDuringMorph(vec3 fine, vec3 coarse, vec2 offset, ivec2 odd, float morph,
                       float heightDifference, float distanceWeight) {
    vec3 normal = mix(fine, coarse, morph);
    vec2 delta = offset - view.lodEyeOffset;
    delta.x -= roundEven(delta.x / lodWorldWidth) * lodWorldWidth;
    vec2 scaledDelta = delta * view.inverseLodEnd;
    float distance = length(vec3(scaledDelta, view.lodEyeHeight * view.inverseLodEnd));
    float band = 1.0 - lodMorphStart;
    float phase = (distance - lodMorphStart) / band;
    if (phase <= 0.0 || phase >= 1.0 || distanceWeight * phase * phase * (3.0 - 2.0 * phase) < morph - 1e-6) return normal;

    // Admission is constant across the draw. In the distance band, account
    // for the varying blend weight and the horizontal collapse of odd knots.
    vec2 phaseGradient = scaledDelta * ((6.0 * distanceWeight * phase * (1.0 - phase)) *
                                         view.inverseLodEnd / (distance * band));
    vec2 shift = vec2(-odd.x, odd.y) * view.step;
    vec2 gradient = -normal.xy + heightDifference * phaseGradient;
    gradient -= phaseGradient * (dot(shift, gradient) / (1.0 + dot(shift, phaseGradient)));
    return vec3(-gradient, 1.0);
}

ivec2 quadrantOrigin(uint quadrant, int halfIntervals) {
    return ivec2(int(quadrant & 1u), int(quadrant >> 1u)) * halfIntervals;
}

float morphAmount(ivec2 grid, vec2 offset, int intervals, float distanceWeight) {
    if (view.inverseLodEnd == 0.0) return 0.0;
    vec2 delta = offset - view.lodEyeOffset;
    delta.x -= roundEven(delta.x / lodWorldWidth) * lodWorldWidth;
    float distance = length(vec3(delta, view.lodEyeHeight) * view.inverseLodEnd);
    float morph = distanceWeight * smoothstep(lodMorphStart, 1.0, distance);

    uint quadrant = (view.flags >> 4u) & 7u;
    bool whole = quadrant == 4u;
    ivec2 minimum = whole ? ivec2(0) : quadrantOrigin(quadrant, intervals / 2);
    ivec2 maximum = minimum + ivec2(whole ? intervals : intervals / 2);
    bool west = grid.x == minimum.x;
    bool east = grid.x == maximum.x;
    bool north = grid.y == minimum.y;
    bool south = grid.y == maximum.y;
    if ((west || east) && (north || south)) {
        uint corner = north ? (west ? 0u : 1u) : (west ? 3u : 2u);
        if ((view.flags & (1u << (27u + corner))) != 0u) return 0.0;
        uint packed = corner == 0u ? view.patchAdmission >> 16u : view.edgeModes >> (8u * corner);
        return max(morph, float(packed & 255u) / 255.0);
    }
    int side = -1;
    if (grid.y == minimum.y) side = 0;
    else if (grid.x == maximum.x) side = 1;
    else if (grid.y == maximum.y) side = 2;
    else if (grid.x == minimum.x) side = 3;
    if (side < 0) return max(morph, float(view.patchAdmission & 65535u) / 65535.0);

    // The coarser side stays on its own lattice while the finer side
    // collapses onto it. Equal-resolution sides share their admission rate.
    uint mode = (view.edgeModes >> (2u * uint(side))) & 3u;
    if (mode == 1u) return 1.0;
    if (mode == 2u) return 0.0;
    return max(morph, sideAdmission(uint(side)));
}

struct SurfaceKnot {
    SurfaceSample sampleValue;
    vec3 normal;
};

SurfaceKnot terrainKnot(sampler2D source, sampler2D previous, ivec2 grid, float step,
                        float northing, float replacement, bool computeNormal) {
    SurfaceSample current = surfaceAt(source, grid, northing);
    vec3 currentNormal = computeNormal ? normalAt(source, grid, current, step, northing) : vec3(0);
    if (replacement < 1.0) {
        SurfaceSample earlier = surfaceAt(previous, grid, northing);
        if (computeNormal) {
            vec3 earlierNormal = normalAt(previous, grid, earlier, step, northing);
            currentNormal = mix(earlierNormal, currentNormal, replacement);
        }
        current = blendSurface(earlier, current, replacement);
    }
    return SurfaceKnot(current, currentNormal);
}

SurfaceKnot startupKnot(ivec2 grid, int intervals, float morph, uint zoom) {
    // Evaluate the already presented surface on the finer lattice. Its
    // NW/NE/SW and NE/SW/SE triangles also determine colors and normals.
    vec2 rootGrid = (vec2(view.startupOffset + grid) - vec2(grid % 2) * morph) * exp2(-float(zoom));
    ivec2 cell = min(ivec2(floor(rootGrid)), ivec2(intervals - 1));
    vec2 f = rootGrid - vec2(cell);
    float step = lodWorldWidth / float(intervals);
    float northing = 0.5 * lodWorldWidth - float(cell.y) * step;
    SurfaceKnot ne = terrainKnot(previousHeights, previousHeights, cell + ivec2(1, 0), step, northing, 1.0, true);
    SurfaceKnot sw = terrainKnot(previousHeights, previousHeights, cell + ivec2(0, 1), step, northing - step, 1.0, true);
    bool southeast = f.x + f.y > 1.0;
    int diagonal = southeast ? 1 : 0;
    SurfaceKnot third = terrainKnot(previousHeights, previousHeights, cell + ivec2(diagonal), step,
                                    northing - float(diagonal) * step, 1.0, true);
    float a = southeast ? 1.0 - f.y : f.x;
    float b = southeast ? 1.0 - f.x : f.y;
    float c = 1.0 - a - b;
    return SurfaceKnot(SurfaceSample(a * ne.sampleValue.projected + b * sw.sampleValue.projected + c * third.sampleValue.projected,
                                     a * ne.sampleValue.elevation + b * sw.sampleValue.elevation + c * third.sampleValue.elevation,
                                     a * ne.sampleValue.shoreline + b * sw.sampleValue.shoreline + c * third.sampleValue.shoreline,
                                     a * ne.sampleValue.chartEdge + b * sw.sampleValue.chartEdge + c * third.sampleValue.chartEdge, 0.0, vec2(0)),
                       a * ne.normal + b * sw.normal + c * third.normal);
}

SurfaceKnot vertexAt(ivec2 grid, int knots, out vec2 offset) {
    ivec2 knot = view.latticeOrigin + ivec2(grid.x, -grid.y);
    offset = view.origin + vec2(knot) * view.step;
    float replacement = float((view.flags >> 9u) & 65535u) / 65535.0;
    uint startupZoom = view.patchAdmission >> 24u;
    float distanceWeight = startupZoom > 0u ? replacement : 1.0;
    // At phase zero the nested triangles exactly reproduce the coarse
    // surface. Distance collapse can then move interior knots gradually.
    float morph = morphAmount(grid, offset, knots - 1, distanceWeight);
    float northing = view.centerNorthing + offset.y;
    float detailReplacement = (view.flags & (1u << 25u)) != 0u ? replacement : 1.0;
    float parentReplacement = (view.flags & (1u << 26u)) != 0u ? replacement : 1.0;
    SurfaceKnot detail = terrainKnot(heights, previousHeights, grid, view.step, northing, detailReplacement,
                                     morph < 1.0);
    SurfaceSample sampleValue = detail.sampleValue;
    vec3 normal = detail.normal;
    if (morph > 0.0) {
        ivec2 odd = grid % 2;
        uint childPosition = (view.flags >> 7u) & 3u;
        ivec2 parentGrid = quadrantOrigin(childPosition, (knots - 1) / 2) + grid / 2;
        vec2 parentOffset = view.origin + vec2(knot - ivec2(odd.x, -odd.y)) * view.step;
        SurfaceKnot target = terrainKnot(parentHeights, previousParentHeights, parentGrid, 2.0 * view.step,
                                         view.centerNorthing + parentOffset.y, parentReplacement, true);
        normal = morph == 1.0 ? target.normal : normalDuringMorph(normal, target.normal, offset, odd, morph,
                                                                      target.sampleValue.projected - sampleValue.projected,
                                                                      distanceWeight);
        offset = morph == 1.0 ? parentOffset : mix(offset, parentOffset, morph);
        sampleValue = blendSurface(sampleValue, target.sampleValue, morph);
    }
    if (startupZoom > 0u && replacement < 1.0) {
        SurfaceKnot root = startupKnot(grid, knots - 1, morph, startupZoom);
        sampleValue = blendSurface(root.sampleValue, sampleValue, replacement);
        normal = mix(root.normal, normal, replacement);
    }
    return SurfaceKnot(sampleValue, normal);
}

void main() {
    int knots = textureSize(heights, 0).x - 2;
    bool split = (gl_VertexIndex & 0x8000) != 0;
    int row = split ? 2 * knots - 1 : knots;
    int id = gl_VertexIndex & 0x7fff;
    ivec2 grid = ivec2(id % row, id / row);
    ivec2 odd = split ? grid % 2 : ivec2(0);
    if (split) grid /= 2;
    // A doubly odd vertex lies on the NE-SW diagonal. All incident
    // triangles evaluate an edge from the same two morphed endpoints.
    bool diagonal = odd.x + odd.y == 2;
    vec2 offset;
    SurfaceKnot a = vertexAt(grid + (diagonal ? ivec2(1, 0) : ivec2(0)), knots, offset);
    SurfaceSample sampleValue = a.sampleValue;
    slopeNormal = a.normal;
    if (any(notEqual(odd, ivec2(0)))) {
        vec2 end;
        SurfaceKnot b = vertexAt(grid + (diagonal ? ivec2(0, 1) : odd), knots, end);
        float sa = a.sampleValue.shoreline, sb = b.sampleValue.shoreline;
        float support = min(a.sampleValue.chartEdge, b.sampleValue.chartEdge);
        // Collapse unused edge vertices exactly onto the first endpoint.
        // This leaves the original triangle intact away from the shoreline.
        if (support > 0.0 && sa * sb < 0.0) {
            float t = sa / (sa - sb);
            offset = mix(offset, end, t);
            sampleValue = blendSurface(a.sampleValue, b.sampleValue, t);
            sampleValue.shoreline = 0.0;
            // Heights are relative to the local water surface on upload.
            sampleValue.projected = mix(sampleValue.projected, 0.0, support);
            sampleValue.elevation = mix(sampleValue.elevation, 0.0, support);
            slopeNormal = mix(a.normal, b.normal, t);
        }
    }
    float height = (view.flags & 4u) != 0u ? 0.0 : sampleValue.projected;
    float distance = dot(offset, vec2(-view.right.y, view.right.x));
    vec2 projected = vec2(dot(offset, view.right), distance * view.cosine + height * view.sine);
    float depth = 0.5 + (distance * view.sine - height * view.cosine) * view.depthScale;
    gl_Position = vec4(projected * view.worldToClip, depth, 1.0);

    surfacePosition = vec4(offset, sampleValue.projected, sampleValue.chartEdge);
    // The fragment selects the palette after interpolating the shore.
    // Restore absolute altitude for the land palette only.
    elevation = sampleValue.elevation + sampleValue.waterPlane;
    waterPlane = sampleValue.waterPlane;
    shoreNormal = sampleValue.shoreGradient;
    shoreline = sampleValue.shoreline;
}
