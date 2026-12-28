#version 450

layout(constant_id = 0) const bool srgbTarget = false;
layout(constant_id = 1) const bool shadeChart = false;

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
    float lodWorldWidth;
    float lodMorphStart;
} view;

layout(location = 0) in vec3 slopeNormal;
layout(location = 1) in float elevation;
layout(location = 2) in float shoreline;
layout(location = 3) in vec4 surfacePosition;
layout(location = 4) in vec2 shoreNormal;
layout(location = 5) in float waterPlane;
layout(location = 0) out vec4 color;

vec3 linearToSrgb(vec3 value) {
    return mix(12.92 * value, 1.055 * pow(value, vec3(1.0 / 2.4)) - 0.055,
               greaterThan(value, vec3(0.0031308)));
}

void main() {
    vec3 normal = normalize(slopeNormal);
    float sunlight = max(0.0, dot(normal, view.sunDirection));
    if (!shadeChart) {
        // Slope limiting can leave both rims of a vertical step lit as flat.
        // Use the displaced face where it is steep and the normals disagree.
        // Take derivatives before discarding any fragments at the shore.
        vec3 face = cross(dFdx(surfacePosition.xyz), dFdy(surfacePosition.xyz));
        if (face.z < 0.0) face = -face;
        face *= inversesqrt(max(dot(face, face), 1e-20));
        float steepness = 1.0 - smoothstep(0.25, 0.82, face.z);
        float difference = 1.0 - smoothstep(0.45, 0.95, dot(normal, face));
        // Interpolate chart gradients along the bank. Triangle derivatives
        // follow individual facets and leave stripes on straight walls.
        float bank = smoothstep(0.75, 1.0, surfacePosition.w) * steepness;
        vec2 edge = shoreNormal * inversesqrt(max(dot(shoreNormal, shoreNormal), 1e-20));
        float align = bank * smoothstep(0.0, 0.1, dot(shoreNormal, shoreNormal));
        vec3 wallNormal = normalize(vec3(edge, 0.25));
        float wall = max(0.0, dot(wallNormal, view.sunDirection));
        float faceLight = max(0.0, dot(face, view.sunDirection));
        sunlight = mix(sunlight, faceLight, steepness * 0.24 * difference * (1.0 - bank));
        sunlight = mix(sunlight, wall, 0.44 * align);
    }
    bool land = shoreline > 0.0;
    if ((land && (view.flags & 1u) == 0u) || (!land && (view.flags & 2u) == 0u)) discard;

    if (shadeChart) {
        // Leave flat areas and chart colors unchanged and darken shaded slopes.
        float shade = 1.0 - view.opacity * view.shading * 0.48 * max(view.sunDirection.z - sunlight, 0.0);
        color = vec4(vec3(clamp(shade, 0.0, 1.0)), 1.0);
        return;
    }

    float depth = sqrt(clamp((waterPlane - elevation) / 80.0, 0.0, 1.0));
    vec3 seabed = mix(vec3(0.38, 0.58, 0.51), vec3(0.23, 0.36, 0.46), depth);
    vec3 albedo = land ? vec3(0.79, 0.66, 0.20) : seabed;
    if ((view.flags & 8u) != 0u && land) {
        albedo = mix(vec3(0.40, 0.58, 0.24), vec3(0.82, 0.75, 0.65), clamp(elevation / 5000.0, 0.0, 1.0));
    }
    vec3 shaded = clamp(albedo * mix(1.0, 0.25 + 1.2 * sunlight, view.shading) * view.paletteLight, 0.0, 1.0);
    color = vec4(srgbTarget ? shaded : linearToSrgb(shaded), view.opacity);
}
