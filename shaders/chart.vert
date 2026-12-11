#version 450

layout(location = 0) in vec2 position;
layout(location = 1) in vec2 pixelOffset;
layout(location = 2) in vec4 rgba;
layout(location = 3) in vec2 uv;
layout(location = 4) in float offsetScale;
layout(location = 0) out vec4 color;
layout(location = 1) out vec2 texturePosition;
layout(location = 2) flat out uint usesAtlas;

layout(constant_id = 0) const bool srgbTarget = false;

// Display colors of the palette tokens, packed like the vertex colors.
layout(set = 0, binding = 1) uniform Palette {
    uvec4 tokens[64];
    vec4 waterPatternUv;
    vec4 waterPatternSizeAndRepeat;
    vec4 waterPatternInkAndShift;
} palette;

layout(push_constant) uniform Transform {
    vec2 tileCenter;
    vec2 worldToClip;
    vec2 pixelToClip;
    vec2 cameraRight;
    vec2 cameraUp;
    float pixelsPerMeter;
    uint oriented;
    uint flags;
    uint reliefFill;
    vec2 layoutOffset;
    vec4 waterPattern;
} transform;

vec3 toLinear(vec3 srgb) {
    return mix(pow((srgb + 0.055) / 1.055, vec3(2.4)), srgb / 12.92,
               lessThanEqual(srgb, vec3(0.04045)));
}

// Catalogue charts store palette tokens: red 1, green 2 and the index in blue.
vec4 displayColor(vec4 stored) {
    uvec4 bytes = uvec4(round(stored * 255.0));
    if (bytes.r != 1u || bytes.g != 2u) return stored;
    return vec4(unpackUnorm4x8(palette.tokens[bytes.b >> 2u][bytes.b & 3u]).rgb, stored.a);
}

vec2 cameraSpace(vec2 world) {
    return vec2(dot(world, transform.cameraRight), dot(world, transform.cameraUp));
}

void main() {
    float scale = 1.0;
    if (offsetScale != 0.0) {
        float worldScale = abs(offsetScale) * transform.pixelsPerMeter;
        scale = offsetScale < 0.0 ? min(worldScale, 1.0) : worldScale;
    }
    vec2 projected = position;
    vec2 offset = pixelOffset * scale;
    if (transform.oriented != 0u) {
        projected = cameraSpace(projected);
        // Solid strokes and world-sized marks follow the chart. Screen-sized
        // atlas text, soundings and aid symbols stay upright at their anchors.
        if ((transform.flags & 1u) == 0u && (uv.x < 0.0 || offsetScale > 0.0)) offset = cameraSpace(offset);
    }
    vec4 display = (transform.flags & 2u) != 0u ? rgba : displayColor(rgba);
    vec3 ink = display.rgb;
    float depth = 0.0;
    if (transform.reliefFill != 0u) {
        // Keep chart area boundaries and hues in gaps without the saturated
        // flat-chart colors appearing as bright patches through the relief.
        float gray = dot(ink, vec3(0.25, 0.5, 0.25));
        ink = mix(vec3(gray), ink, 0.375);
        depth = 1.0;
    }
    gl_Position = vec4(transform.tileCenter + projected * transform.worldToClip +
                       (offset + transform.layoutOffset) * transform.pixelToClip, depth, 1.0);
    color = vec4(srgbTarget ? toLinear(ink) : ink, display.a);
    // The OpenSeaMap unknown-depth water token selects PRTSUR01. Solid
    // polygons supply chart-space coordinates to repeat the atlas glyph.
    bool patternedWater = uv.x < 0.0 && transform.reliefFill == 0u && (transform.flags & 2u) == 0u &&
                          all(equal(uvec3(round(rgba.rgb * 255.0)), uvec3(1u, 2u, 254u)));
    texturePosition = patternedWater
        ? (vec2(position.x, -position.y) + transform.waterPattern.xy) * transform.pixelsPerMeter +
          transform.waterPattern.zw
        : uv;
    usesAtlas = patternedWater ? 2u : (uv.x >= 0.0 ? 1u : 0u);
}
