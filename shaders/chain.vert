#version 450

// One mooring chain per draw. Six vertices cover a quad along the chain,
// from the buoy at sea level to the seabed below it.
layout(push_constant) uniform Chain {
    vec4 ends;     // Top and bottom, in framebuffer pixels from the top left.
    vec2 depths;   // Normalized device depth of the top and bottom, as the terrain.
    vec2 viewport; // Framebuffer size in pixels.
    vec4 color;
    float width;   // Face-on link width, in framebuffer pixels.
    float pitch;   // Distance between link centers.
    float stroke;  // Wire thickness.
} chain;

// Across and along the chain, in pixels from its top.
layout(location = 0) out vec2 local;

void main() {
    const int corners[6] = int[](0, 1, 2, 2, 1, 3);
    int corner = corners[gl_VertexIndex];
    float side = (corner & 1) == 0 ? -1.0 : 1.0;
    float end = corner < 2 ? 0.0 : 1.0;
    vec2 span = chain.ends.zw - chain.ends.xy;
    float extent = max(length(span), 1e-3);
    vec2 along = span / extent;
    vec2 across = vec2(-along.y, along.x);
    // One pixel of margin keeps the antialiased wire inside the quad.
    float halfWidth = 0.5 * chain.width + 1.0;
    vec2 pixel = mix(chain.ends.xy, chain.ends.zw, end) + across * (side * halfWidth);
    gl_Position = vec4(pixel / chain.viewport * 2.0 - 1.0, mix(chain.depths.x, chain.depths.y, end), 1.0);
    local = vec2(side * halfWidth, end * extent);
}
