#version 450

layout(location = 0) in vec2 position;
#if defined(FORMAT_GLYPH)
layout(location = 1) in vec4 uvBounds;
layout(location = 2) in vec4 rgba;
layout(location = 3) in vec4 offsets01;
layout(location = 4) in vec4 offsets23;
layout(location = 5) in float offsetScale;
#elif defined(FORMAT_SOLID) || defined(FORMAT_UNIFORM)
#ifndef FORMAT_UNIFORM
layout(location = 2) in vec4 rgba;
#endif
const vec2 pixelOffset = vec2(0);
const vec2 uv = vec2(-1, 0);
const float offsetScale = 0;
#else
layout(location = 1) in vec2 pixelOffset;
layout(location = 2) in vec4 rgba;
layout(location = 3) in vec2 uv;
layout(location = 4) in float offsetScale;
#endif
layout(location = 0) out vec4 color;
layout(location = 1) out vec2 texturePosition;
layout(location = 2) flat out uint usesAtlas;
layout(location = 3) out vec2 pagePosition;
// Distance from the middle of a pen and half its width, in pixels.
layout(location = 4) out vec2 penEdge;

layout(constant_id = 0) const bool srgbTarget = false;

// Display colors of the palette tokens, packed like the vertex colors.
layout(set = 0, binding = 1) uniform Palette {
    uvec4 tokens[64];
    vec4 waterUv;
    vec4 waterSizeAndRepeat;
    vec4 waterInkAndShift;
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
    float glyphScale;
    uint uniformColor;
    vec2 waterOffset;
    vec2 waterPhase;
    vec2 pageCenter;
    vec2 pageScale;
    // Dims charts without palette tokens at dusk and night.
    float light;
} transform;

vec3 toLinear(vec3 srgb) {
    return mix(pow((srgb + 0.055) / 1.055, vec3(2.4)), srgb / 12.92,
               lessThanEqual(srgb, vec3(0.04045)));
}

// Catalogue charts store palette tokens: red 1, green 2 and the index in blue.
vec4 displayColor(vec4 stored) {
    uvec4 bytes = uvec4(round(stored * 255.0));
    if (bytes.r != 1u || bytes.g != 2u) return vec4(stored.rgb * transform.light, stored.a);
    return vec4(unpackUnorm4x8(palette.tokens[bytes.b >> 2u][bytes.b & 3u]).rgb, stored.a);
}

vec2 cameraSpace(vec2 world) {
    return vec2(dot(world, transform.cameraRight), dot(world, transform.cameraUp));
}

void main() {
#ifdef FORMAT_UNIFORM
    uint packed = transform.uniformColor;
    if ((packed & 65535u) == 0x0201u && (transform.flags & 2u) == 0u) {
        uint index = (packed >> 16u) & 255u;
        packed = (palette.tokens[index >> 2u][index & 3u] & 0xffffffu) | (packed & 0xff000000u);
    }
    vec4 display = unpackUnorm4x8(packed);
    if ((transform.uniformColor & 65535u) != 0x0201u) display.rgb *= transform.light;
#elif defined(FORMAT_GLYPH)
    const int quad[6] = int[](0, 1, 2, 2, 1, 3);
    int c = quad[gl_VertexIndex];
    vec4 row = c < 2 ? offsets01 : offsets23;
    vec2 pixelOffset = (c & 1) == 0 ? row.xy : row.zw;
    vec2 uv = vec2((c & 1) == 0 ? uvBounds.x : uvBounds.z, c < 2 ? uvBounds.y : uvBounds.w);
#endif
    float scale = 1.0;
    // A light ring or sector around its light. See isDisplayFigure and figurePen.
    bool drawnPen = uv.x < -1.5;
    uint packedPen = drawnPen ? uint(-uv.x - 1.5) : 0u;
    bool figure = drawnPen || (uv.x < 0.0 && uv.y > 0.0 && offsetScale < 0.0);
    if (offsetScale != 0.0) {
        float worldScale = abs(offsetScale) * transform.pixelsPerMeter;
        float minimum = drawnPen ? float(packedPen >> 12u) / 1023.0 : figure ? uv.y : 0.0;
        scale = offsetScale < 0.0 ? clamp(worldScale, minimum, 1.0) : worldScale;
    }
    vec2 projected = position;
    vec2 offset = pixelOffset * (scale * transform.glyphScale);
    if (transform.oriented != 0u) {
        projected = cameraSpace(projected);
        // A bounded line decoration follows its path even when adjacent
        // point symbols and captions stay upright. See ChartOffsets.
        bool pen = uv.x < 0.0 && offsetScale < 0.0 && !figure;
        bool line = (transform.flags & 4u) != 0u;
        if (pen || figure || line || ((transform.flags & 1u) == 0u && (uv.x < 0.0 || offsetScale > 0.0))) {
            if (pen) {
                // Transform the pen normal by the inverse transpose. A tilted
                // map foreshortens the path, but the screen pen stays legible.
                vec2 normal = cameraSpace(offset);
                normal.y /= dot(transform.cameraUp, transform.cameraUp);
                offset = normal * (length(offset) / max(length(normal), 1e-12));
            } else {
                offset = cameraSpace(offset);
            }
        }
    }
    penEdge = vec2(0);
    if (drawnPen) {
        // A small ring keeps a legible line. The extra pixel on each side
        // leaves room for the smoothed edge.
        vec2 normal = vec2(cos(uv.y), sin(uv.y));
        if (transform.oriented != 0u) {
            normal = cameraSpace(normal);
            normal.y /= dot(transform.cameraUp, transform.cameraUp);
            normal = normalize(normal);
        }
        float halfWidth = float(packedPen & 2047u) / 64.0 * max(scale * transform.glyphScale, 0.6);
        penEdge = vec2((packedPen & 2048u) != 0u ? halfWidth + 1.0 : -halfWidth - 1.0, halfWidth);
        offset += normal * penEdge.x;
    } else if ((transform.flags & 2u) != 0u && uv.x < 0.0 && uv.y > 0.0) {
        // An overlay stroke arrives at its final corners. See OverlayPaint::pen.
        penEdge = pixelOffset;
        offset = vec2(0);
    }
#ifndef FORMAT_UNIFORM
    vec4 display = (transform.flags & 2u) != 0u ? rgba : displayColor(rgba);
#endif
    vec3 ink = display.rgb;
    float depth = 0.0;
    if (transform.reliefFill == 1u) {
        // Keep chart area boundaries and hues in gaps without the saturated
        // flat-chart colors appearing as bright patches through the relief.
        float gray = dot(ink, vec3(0.25, 0.5, 0.25));
        ink = mix(vec3(gray), ink, 0.375);
    }
    if (transform.reliefFill != 0u) depth = 1.0;
    gl_Position = vec4(transform.tileCenter + projected * transform.worldToClip +
                       (offset + transform.layoutOffset) * transform.pixelToClip, depth, 1.0);
    // Entire triangles can span many mesh pages. Clip the final projected
    // position, including pixel offsets, in Mercator space even on rotated views.
    pagePosition = vec2(0);
    if (transform.pageScale.x > 0.0) {
        vec2 camera = gl_Position.xy / transform.worldToClip;
        vec2 up = transform.cameraUp;
        vec2 world = camera.x * transform.cameraRight + camera.y * up / dot(up, up);
        pagePosition = (world - transform.pageCenter) * transform.pageScale;
    }
    color = vec4(srgbTarget ? toLinear(ink) : ink, display.a);
    // Community depth fills use 245-249 and unknown water uses 250. Test the stored bytes before
    // palette resolution, including the compact uniform-color mesh format.
#ifdef FORMAT_UNIFORM
    uint token = transform.uniformColor;
#else
    uint token = packUnorm4x8(rgba);
#endif
    bool water = uv.x < 0.0 && (transform.flags & 2u) == 0u && (token & 0xffffu) == 0x0201u &&
                 ((token >> 16u) & 255u) - 245u <= 5u;
    texturePosition = water ? (vec2(position.x, -position.y) + transform.waterOffset) *
                              transform.pixelsPerMeter + transform.waterPhase : uv;
    usesAtlas = water ? 2u : uv.x >= 0.0 ? 1u : 0u;
}
