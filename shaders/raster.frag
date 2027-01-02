#version 450

layout(set = 0, binding = 0) uniform sampler2D chartTexture;
layout(location = 0) in vec2 texturePosition;
layout(location = 1) flat in uint filtered;
layout(location = 2) flat in float light;
layout(location = 0) out vec4 outputColor;
layout(constant_id = 0) const bool srgbTarget = false;

vec3 toLinear(vec3 srgb) {
    return mix(pow((srgb + 0.055) / 1.055, vec3(2.4)), srgb / 12.92,
               lessThanEqual(srgb, vec3(0.04045)));
}

// Straight-alpha tiles need a coverage-weighted sample where the bilinear
// footprint straddles a cutline. Preserve the hardware path in the interior.
vec4 covered(ivec2 p, ivec2 size) {
    vec4 c = texelFetch(chartTexture, clamp(p, ivec2(0), size - 1), 0);
    return vec4(c.rgb * c.a, c.a);
}

void main() {
    vec4 sampleColor = texture(chartTexture, texturePosition);
    if (filtered != 0u && sampleColor.a > 0.0 && sampleColor.a < 1.0) {
        ivec2 size = textureSize(chartTexture, 0);
        vec2 p = texturePosition * vec2(size) - 0.5;
        ivec2 i = ivec2(floor(p));
        vec2 f = fract(p);
        sampleColor = mix(mix(covered(i, size), covered(i + ivec2(1, 0), size), f.x),
                          mix(covered(i + ivec2(0, 1), size), covered(i + ivec2(1, 1), size), f.x), f.y);
        if (sampleColor.a > 0.0) sampleColor.rgb /= sampleColor.a;
    }
    // A scan has one set of colors. It is dimmed for dusk and night.
    sampleColor.rgb *= light;
    outputColor = vec4(srgbTarget ? toLinear(sampleColor.rgb) : sampleColor.rgb, sampleColor.a);
}
