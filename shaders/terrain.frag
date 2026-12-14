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
layout(location = 0) out vec4 color;

vec3 linearToSrgb(vec3 value) {
    return mix(12.92 * value, 1.055 * pow(value, vec3(1.0 / 2.4)) - 0.055,
               greaterThan(value, vec3(0.0031308)));
}

void main() {
    bool land = shoreline > 0.0;
    if ((land && (view.flags & 1u) == 0u) || (!land && (view.flags & 2u) == 0u)) discard;

    float sunlight = max(0.0, dot(normalize(slopeNormal), view.sunDirection));
    if (shadeChart) {
        // Leave flat areas and chart colors unchanged and darken shaded slopes.
        float shade = 1.0 - view.opacity * view.shading * 0.48 * max(view.sunDirection.z - sunlight, 0.0);
        color = vec4(vec3(clamp(shade, 0.0, 1.0)), 1.0);
        return;
    }

    float depth = sqrt(clamp(-elevation / 80.0, 0.0, 1.0));
    vec3 seabed = mix(vec3(0.38, 0.58, 0.51), vec3(0.23, 0.36, 0.46), depth);
    vec3 albedo = land ? vec3(0.79, 0.66, 0.20) : seabed;
    if ((view.flags & 8u) != 0u && land) {
        albedo = mix(vec3(0.40, 0.58, 0.24), vec3(0.82, 0.75, 0.65), clamp(elevation / 5000.0, 0.0, 1.0));
    }
    vec3 shaded = clamp(albedo * mix(1.0, 0.25 + 1.2 * sunlight, view.shading) * view.paletteLight, 0.0, 1.0);
    color = vec4(srgbTarget ? shaded : linearToSrgb(shaded), view.opacity);
}
