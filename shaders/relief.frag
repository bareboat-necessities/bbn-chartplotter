#version 450

layout(location = 0) in vec3 reliefNormal;
layout(location = 1) in float elevation;
layout(location = 2) flat in uint shoreline;
layout(location = 3) flat in uint material;
layout(location = 4) in float classificationElevation;
layout(location = 7) in vec4 reliefEdgeDistance;
layout(location = 8) flat in uint featherPass;
layout(location = 9) in vec4 coverageClip;
layout(location = 0) out vec4 color;

layout(constant_id = 0) const bool srgbTarget = false;

// Directional sunlight and land/sea-floor albedos from Experiment 1,
// with normals using east, north and up axes.
const vec3 sunDirection = normalize(vec3(-0.86, -0.38, 0.34));
const vec3 landAlbedo = vec3(0.79, 0.66, 0.20);
const uint inferredMaterial = 0u;
const uint landMaterial = 1u;

vec3 linearToSrgb(vec3 value) {
    return mix(12.92 * value, 1.055 * pow(value, vec3(1.0 / 2.4)) - 0.055,
               greaterThan(value, vec3(0.0031308)));
}

#ifdef OFFSHORE_NORMALS
layout(set = 0, binding = 0) uniform sampler2D oceanNormals;
layout(location = 5) in vec2 normalUv;
layout(location = 6) flat in vec2 normalSettings;

// Two 16-bit octahedral coordinates in an ordinary RGBA8 image.
vec3 knotNormal(ivec2 p) {
    vec4 bytes = round(texelFetch(oceanNormals, p, 0) * 255.0);
    vec2 xy = (bytes.xz + 256.0 * bytes.yw) / 32767.0 - 1.0;
    return normalize(vec3(xy, max(0.0, 1.0 - abs(xy.x) - abs(xy.y))));
}

vec3 offshoreNormal() {
    ivec2 intervals = textureSize(oceanNormals, 0) - ivec2(1);
    vec2 p = clamp(normalUv, 0.0, 1.0) * vec2(intervals);
    ivec2 cell = min(ivec2(p), intervals - ivec2(1));
    vec2 f = p - vec2(cell);
    vec3 ne = knotNormal(cell + ivec2(1, 0));
    vec3 sw = knotNormal(cell + ivec2(0, 1));
    float nwWeight = 1.0 - f.x - f.y;
    vec3 n;
    if (nwWeight >= 0.0) {
        n = nwWeight * knotNormal(cell) + f.x * ne + f.y * sw;
    } else {
        n = -nwWeight * knotNormal(cell + ivec2(1)) + (1.0 - f.y) * ne + (1.0 - f.x) * sw;
    }
    n.z *= normalSettings.x;
    // Reconciled edges may have extra vertices from the adjacent tile.
    if (normalSettings.y > 0.5) {
        vec2 distanceToEdge = min(p, vec2(intervals) - p);
        n = mix(reliefNormal, n, clamp(min(distanceToEdge.x, distanceToEdge.y), 0.0, 1.0));
    }
    return n;
}
#endif

void main() {
    if (any(lessThan(coverageClip.xy, vec2(0.0))) || any(lessThanEqual(coverageClip.zw, vec2(0.0)))) discard;
    if (shoreline != 0u) {
        const vec3 ink = vec3(0.035, 0.10, 0.115);
        color = vec4(srgbTarget ? ink : linearToSrgb(ink), 0.78);
        return;
    }
    float nearestEdge = min(min(reliefEdgeDistance.x, reliefEdgeDistance.y),
                            min(reliefEdgeDistance.z, reliefEdgeDistance.w));
    float opacity = smoothstep(0.0, 1.0, nearestEdge);
    if ((featherPass == 1u && opacity < 1.0) || (featherPass == 2u && (opacity <= 0.0 || opacity >= 1.0))) {
        discard;
    }
    float depth = sqrt(clamp(-elevation / 40.0, 0.0, 1.0));
    vec3 seabed = mix(vec3(0.38, 0.58, 0.51), vec3(0.23, 0.36, 0.46), depth);
    bool land = material == landMaterial || (material == inferredMaterial && classificationElevation > 0.0);
    vec3 albedo = land ? landAlbedo : seabed;
#ifdef OFFSHORE_NORMALS
    vec3 normal = offshoreNormal();
#else
    vec3 normal = reliefNormal;
#endif
    float direct = max(0.0, dot(normalize(normal), sunDirection));
    vec3 shaded = clamp(albedo * (0.14 + 1.45 * direct), 0.0, 1.0);
    color = vec4(srgbTarget ? shaded : linearToSrgb(shaded), opacity);
}
