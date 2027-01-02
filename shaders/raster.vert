#version 450

layout(location = 0) out vec2 texturePosition;
layout(location = 1) flat out uint filtered;
layout(location = 2) flat out float light;

layout(push_constant) uniform Transform {
    vec2 corners[4];
    vec2 textureStart;
    vec2 textureEnd;
    uint filtered;
    float light;
} transform;

void main() {
    vec2 corner = vec2(float(gl_VertexIndex & 1), float(gl_VertexIndex >> 1));
    filtered = transform.filtered;
    light = transform.light;
    texturePosition = mix(transform.textureStart, transform.textureEnd, corner);
    gl_Position = vec4(transform.corners[gl_VertexIndex], 0.0, 1.0);
}
