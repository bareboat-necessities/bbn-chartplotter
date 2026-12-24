#version 450

// One triangle covers the screen. Mercator angles are linear across it.
layout(push_constant) uniform Night {
    vec2 center;      // Mercator easting from the sun and northing, in radians.
    vec2 right;       // Change from the center to the right edge.
    vec2 down;        // Change from the center to the bottom edge.
    float declination; // Latitude of the sun, in radians.
    float opacity;
} night;

layout(location = 0) out vec2 position;

void main() {
    vec2 clip = vec2(gl_VertexIndex == 1 ? 3.0 : -1.0, gl_VertexIndex == 2 ? 3.0 : -1.0);
    position = night.center + night.right * clip.x + night.down * clip.y;
    gl_Position = vec4(clip, 0.0, 1.0);
}
